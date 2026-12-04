// SPDX-License-Identifier: AGPL-3.0-only
#include "usb_gamepad.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gamepad_protocol.hpp"
#include "usb/usb_helpers.h"
#include "usb/usb_host.h"

namespace tab5tris {
namespace {
constexpr auto tag = "usb_gamepad";
constexpr int interfaceNumber = 0;
constexpr int packetSize = 64;
// The last USB command keeps the receiver in USB mode. Then select full reports.
constexpr uint8_t switchCommands[]{0x02, 0x03, 0x02, 0x04};
constexpr unsigned switchSetupSteps = std::size(switchCommands) + 2;
constexpr int64_t rumbleIntervalUs = 30'000;
constexpr int64_t rumbleRefreshUs = 45'000;
constexpr uint32_t rumbleStrengthMask = 0x0f;
constexpr uint32_t rumbleTimeMask = UINT32_MAX >> 4;
// Store the latest strength together with its time so a stalled game cannot
// leave the motors running. USB transfers stay on the controller task.
std::atomic<uint32_t> rumbleRequest{0};
usb_host_client_handle_t client;
portMUX_TYPE readingLock = portMUX_INITIALIZER_UNLOCKED;
GamepadReading reading;

// Only the client task and its callbacks touch the connection and transfers.
struct Connection {
    usb_device_handle_t device = nullptr;
    usb_transfer_t* input = nullptr;
    usb_transfer_t* output = nullptr;
    GamepadProtocol protocol = GamepadProtocol::Hid;
    uint16_t vendor = 0;
    uint16_t product = 0;
    unsigned command = 0;
    uint8_t expectedAck = 0;
    int64_t nextCommand = 0;
    uint8_t outputSequence = 0;
    unsigned lastRumble = 0;
    int64_t lastRumbleAt = 0;
    bool rumbleTransfer = false;
    bool rumbleFailed = false;
    bool loggedRumble = false;
    bool claimed = false;
    bool inputPending = false;
    bool outputPending = false;
    bool stopping = false;
} pad;

void stop()
{
    if (pad.stopping) return;
    pad.stopping = true;
    portENTER_CRITICAL(&readingLock);
    const bool wasConnected = reading.connected;
    reading = {};
    portEXIT_CRITICAL(&readingLock);
    if (wasConnected) ESP_LOGI(tag, "Gamepad disconnected");
    if (pad.inputPending) {
        usb_host_endpoint_halt(pad.device, pad.input->bEndpointAddress);
        usb_host_endpoint_flush(pad.device, pad.input->bEndpointAddress);
    }
    if (pad.outputPending) {
        usb_host_endpoint_halt(pad.device, pad.output->bEndpointAddress);
        usb_host_endpoint_flush(pad.device, pad.output->bEndpointAddress);
    }
}

void close()
{
    if (pad.claimed) usb_host_interface_release(client, pad.device, interfaceNumber);
    usb_host_device_close(client, pad.device);
    if (pad.input) usb_host_transfer_free(pad.input);
    if (pad.output) usb_host_transfer_free(pad.output);
    pad = {};
}

void submitInput()
{
    pad.inputPending = usb_host_transfer_submit(pad.input) == ESP_OK;
    if (!pad.inputPending) stop();
}

void readInput(usb_transfer_t* transfer)
{
    pad.inputPending = false;
    if (pad.stopping) return;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        stop();
        return;
    }
    const auto* report = transfer->data_buffer;
    const auto size = transfer->actual_num_bytes;
    if (pad.expectedAck && size >= 2 && report[0] == 0x81 && report[1] == pad.expectedAck) {
        pad.expectedAck = 0;
        pad.nextCommand = esp_timer_get_time();
    }
    uint16_t held;
    int battery;
    if (decodeGamepadPacket(pad.protocol, report, size, held, battery)) {
        portENTER_CRITICAL(&readingLock);
        const bool first = !reading.connected;
        reading.vendor = pad.vendor;
        reading.product = pad.product;
        reading.connected = true;
        ++reading.reports;
        reading.keys.pressed |= held & ~reading.keys.held;
        reading.keys.held = held;
        if (battery >= 0) reading.battery = battery;
        portEXIT_CRITICAL(&readingLock);
        if (first) ESP_LOGI(tag, "Gamepad %04x:%04x sending input", pad.vendor, pad.product);
    }
    submitInput();
}

void outputComplete(usb_transfer_t* transfer)
{
    pad.outputPending = false;
    if (transfer->status == USB_TRANSFER_STATUS_NO_DEVICE) {
        stop();
    } else if (pad.rumbleTransfer && transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
        pad.rumbleFailed = true;
        ESP_LOGW(tag, "Controller rumble transfer failed: %d", transfer->status);
    } else if (pad.rumbleTransfer && pad.lastRumble && !pad.loggedRumble) {
        pad.loggedRumble = true;
        ESP_LOGI(tag, "Controller rumble output active");
    }
}

void sendSwitchCommand()
{
    auto* packet = pad.output->data_buffer;
    std::memset(packet, 0, packetSize);
    const auto now = esp_timer_get_time();
    pad.expectedAck = 0;
    pad.rumbleTransfer = pad.command == switchSetupSteps - 1;
    if (pad.command < std::size(switchCommands)) {
        packet[0] = 0x80;
        packet[1] = switchCommands[pad.command];
        if (packet[1] != 0x04) pad.expectedAck = packet[1];
    } else {
        constexpr uint8_t neutral[]{0, 1, 0x40, 0x40, 0, 1, 0x40, 0x40};
        packet[0] = 0x01;
        packet[1] = pad.outputSequence++ & 0x0f;
        std::memcpy(packet + 2, neutral, sizeof(neutral));
        packet[10] = pad.rumbleTransfer ? 0x48 : 0x03;
        packet[11] = pad.rumbleTransfer ? 1 : 0x30;
    }
    pad.nextCommand = now + (pad.expectedAck ? 75'000 : 10'000);
    pad.outputPending = usb_host_transfer_submit(pad.output) == ESP_OK;
    if (pad.outputPending) ++pad.command;
    else if (pad.rumbleTransfer) {
        pad.rumbleFailed = true;
        ++pad.command;
    } else stop();
}

unsigned requestedRumble(int64_t now)
{
    const auto request = rumbleRequest.load(std::memory_order_relaxed);
    const auto age = (uint32_t(now / 1000) - (request >> 4)) & rumbleTimeMask;
    return age < 100 ? request & rumbleStrengthMask : 0;
}

void sendRumble(unsigned strength, int64_t now)
{
    const auto size = encodeGamepadRumble(pad.protocol, strength, pad.outputSequence++,
                                        pad.output->data_buffer, packetSize);
    pad.output->num_bytes = size;
    pad.rumbleTransfer = true;
    pad.outputPending = size && usb_host_transfer_submit(pad.output) == ESP_OK;
    if (pad.outputPending) {
        pad.lastRumble = strength;
        pad.lastRumbleAt = now;
    } else {
        pad.rumbleFailed = true;
        ESP_LOGW(tag, "Could not send controller rumble");
    }
}

esp_err_t configure(usb_device_handle_t device, GamepadProtocol protocol)
{
    const usb_config_desc_t* config = nullptr;
    const auto descriptor = usb_host_get_active_config_descriptor(device, &config);
    if (descriptor != ESP_OK) return descriptor;
    int interfaceOffset = 0;
    const auto* iface = usb_parse_interface_descriptor(config, interfaceNumber, 0, &interfaceOffset);
    if (!iface) return ESP_ERR_NOT_FOUND;
    if (protocol == GamepadProtocol::XInput &&
        (iface->bInterfaceClass != 0xff || iface->bInterfaceSubClass != 0x5d || iface->bInterfaceProtocol != 1))
        return ESP_ERR_NOT_SUPPORTED;
    if (protocol == GamepadProtocol::Switch && iface->bInterfaceClass != USB_CLASS_HID) return ESP_ERR_NOT_SUPPORTED;

    const usb_ep_desc_t* input = nullptr;
    const usb_ep_desc_t* output = nullptr;
    for (int index = 0; index < iface->bNumEndpoints; ++index) {
        int offset = interfaceOffset;
        const auto* ep = usb_parse_endpoint_descriptor_by_index(iface, index, config->wTotalLength, &offset);
        if (!ep || (ep->bmAttributes & 3) != USB_TRANSFER_TYPE_INTR) continue;
        if (ep->bEndpointAddress & 0x80) input = ep;
        else output = ep;
    }
    if (!input || !USB_EP_DESC_GET_MPS(input) ||
        (protocol == GamepadProtocol::Switch && !output)) return ESP_ERR_NOT_FOUND;

    auto result = usb_host_interface_claim(client, device, interfaceNumber, 0);
    if (result != ESP_OK) return result;
    pad.claimed = true;
    const int inputSize = USB_EP_DESC_GET_MPS(input);
    result = usb_host_transfer_alloc(inputSize, 0, &pad.input);
    if (result != ESP_OK) return result;
    pad.input->device_handle = device;
    pad.input->bEndpointAddress = input->bEndpointAddress;
    pad.input->num_bytes = inputSize;
    pad.input->callback = readInput;
    if (output) {
        result = usb_host_transfer_alloc(packetSize, 0, &pad.output);
        if (result != ESP_OK) return protocol == GamepadProtocol::Switch ? result : ESP_OK;
        pad.output->device_handle = device;
        pad.output->bEndpointAddress = output->bEndpointAddress;
        pad.output->num_bytes = packetSize;
        pad.output->callback = outputComplete;
    }
    return ESP_OK;
}

void connect(uint8_t address)
{
    usb_device_handle_t device;
    if (usb_host_device_open(client, address, &device) != ESP_OK) return;
    const usb_device_desc_t* desc = nullptr;
    if (usb_host_get_device_descriptor(device, &desc) == ESP_OK) {
        const auto protocol = gamepadProtocol(desc->idVendor, desc->idProduct);
        if (protocol != GamepadProtocol::Hid) {
            pad.device = device;
            pad.protocol = protocol;
            pad.vendor = desc->idVendor;
            pad.product = desc->idProduct;
            const auto result = configure(device, protocol);
            if (result == ESP_OK) {
                ESP_LOGI(tag, "Gamepad %04x:%04x USB interface ready", pad.vendor, pad.product);
                submitInput();
            } else {
                ESP_LOGW(tag, "Gamepad %04x:%04x setup: %s", pad.vendor, pad.product, esp_err_to_name(result));
                stop();
            }
            return;
        }
    }
    usb_host_device_close(client, device);
}

void events(const usb_host_client_event_msg_t* event, void*)
{
    if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV && !pad.device)
        connect(event->new_dev.address);
    if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE && event->dev_gone.dev_hdl == pad.device)
        stop();
}

void worker(void*)
{
    for (;;) {
        if (pad.stopping && !pad.inputPending && !pad.outputPending) close();
        const auto now = esp_timer_get_time();
        const bool initializing = pad.output && !pad.stopping && pad.protocol == GamepadProtocol::Switch &&
                                  pad.command < switchSetupSteps;
        if (initializing && !pad.outputPending && now >= pad.nextCommand)
            sendSwitchCommand();
        const bool canRumble = pad.output && !pad.stopping && !initializing && !pad.rumbleFailed;
        const auto strength = canRumble ? requestedRumble(now) : 0;
        if (canRumble && !pad.outputPending && now - pad.lastRumbleAt >= rumbleIntervalUs &&
            (strength != pad.lastRumble || (strength && now - pad.lastRumbleAt >= rumbleRefreshUs))) {
            sendRumble(strength, now);
        }
        const bool poll = initializing || (canRumble && (strength || pad.lastRumble));
        usb_host_client_handle_events(client, poll ? pdMS_TO_TICKS(10) : portMAX_DELAY);
    }
}
}

esp_err_t startProtocolGamepads()
{
    usb_host_client_config_t config{};
    config.max_num_event_msg = 8;
    config.async.client_event_callback = events;
    const auto error = usb_host_client_register(&config, &client);
    if (error != ESP_OK) return error;
    if (xTaskCreatePinnedToCore(worker, "usb_gamepad", 4096, nullptr, 6, nullptr, 0) != pdPASS) {
        usb_host_client_deregister(client);
        client = nullptr;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

GamepadReading readProtocolGamepad()
{
    portENTER_CRITICAL(&readingLock);
    const auto sample = reading;
    reading.keys.pressed = 0;
    portEXIT_CRITICAL(&readingLock);
    return sample;
}

bool protocolGamepadConnected()
{
    portENTER_CRITICAL(&readingLock);
    const bool connected = reading.connected;
    portEXIT_CRITICAL(&readingLock);
    return connected;
}

void setProtocolGamepadRumble(unsigned strength)
{
    strength = std::min(strength, 8u);
    const uint32_t request = strength ? (uint32_t(esp_timer_get_time() / 1000) << 4) | strength : 0;
    const uint32_t previous = rumbleRequest.exchange(request, std::memory_order_relaxed);
    if ((previous & rumbleStrengthMask) != strength && client)
        usb_host_client_unblock(client);
}

}
