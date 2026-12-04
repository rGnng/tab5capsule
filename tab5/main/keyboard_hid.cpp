// SPDX-License-Identifier: AGPL-3.0-only
#include "keyboard_hid.hpp"

#include "keys.hpp"
#include "gamepad_hid.hpp"

namespace tab5tris {
namespace {
uint16_t keyForUsage(uint32_t usage)
{
    switch (usage) {
        case 0x50: return Left;
        case 0x4f: return Right;
        case 0x51: return Down;
        case 0x52: return Up;
        case 0x1b: return RotateClockwise;
        case 0x1d: return RotateAnticlockwise;
        case 0x2c: return Drop;
        case 0x06: return Hold;
        case 0x28: case 0x58: return Play;
        case 0x29: return Pause;
        case 0x15: return Reset;
        case 0x04: return Rotate180;
        case 0x16: return Zone;
        case 0x2b: return Select;
        default: return usage >= 4 && usage <= 0xe7 ? Other : 0;
    }
}

struct Global {
    uint32_t page = 0;
    uint32_t width = 0;
    uint32_t count = 0;
    uint8_t reportId = 0;
    int32_t minimum = 0;
    int32_t maximum = 0;
};

struct Local {
    std::array<uint32_t, 16> usages{};
    size_t count = 0;
    uint32_t first = 0;
    uint32_t last = 0;
    bool range = false;
};

uint32_t bits(const uint8_t* data, uint32_t offset, unsigned width)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
        const auto bit = offset + i;
        value |= uint32_t((data[bit / 8] >> (bit % 8)) & 1) << i;
    }
    return value;
}
int32_t signedValue(uint32_t value, unsigned width)
{
    if (width == 0 || width >= 32) return static_cast<int32_t>(value);
    const uint32_t sign = 1U << (width - 1);
    return static_cast<int32_t>((value ^ sign) - sign);
}

uint16_t buttonKey(unsigned usage, bool extended = false)
{
    constexpr uint16_t buttons[] = {
        RotateClockwise, RotateAnticlockwise, Play, Rotate180, Zone, Hold, Select, Pause,
    };
    if (extended) {
        if (usage == 7) return Zone;
        if (usage == 8) return Hold;
        if (usage == 9) return Select;
        if (usage == 10) return Pause;
    }
    return usage >= 1 && usage <= std::size(buttons) ? buttons[usage - 1] : Other;
}
}

static KeyboardLayout parseDescriptor(const uint8_t* descriptor, size_t size, GamepadLayout* pad, bool* complete = nullptr)
{
    KeyboardLayout result;
    if (!descriptor) {
        return result;
    }
    Global global;
    std::array<Global, 4> globalStack{};
    size_t stackDepth = 0;
    Local local;
    std::array<uint16_t, 256> offsets{};
    unsigned depth = 0;
    unsigned keyboardDepth = 0;
    unsigned padDepth = 0;
    constexpr uint32_t maxReportBits = 1024;

    for (size_t offset = 0; offset < size;) {
        const uint8_t item = descriptor[offset++];
        if (item == 0xfe) {
            if (size - offset < 2 || descriptor[offset] > size - offset - 2) {
                return {};
            }
            offset += 2 + descriptor[offset];
            continue;
        }
        const unsigned code = item & 3;
        const size_t bytes = code == 3 ? 4 : code;
        if (bytes > size - offset) {
            return {};
        }
        uint32_t value = 0;
        for (size_t i = 0; i < bytes; ++i) {
            value |= uint32_t(descriptor[offset++]) << (8 * i);
        }

        switch (item & 0xfc) {
            case 0x04: global.page = value; break;
            case 0x14: global.minimum = signedValue(value, bytes * 8); break;
            case 0x24: global.maximum = global.minimum < 0 ? signedValue(value, bytes * 8) : static_cast<int32_t>(value); break;
            case 0x74: global.width = value; break;
            case 0x94: global.count = value; break;
            case 0x84:
                if (value == 0 || value > 255) {
                    return {};
                }
                global.reportId = value;
                result.reportIds = true;
                break;
            case 0xa4:
                if (stackDepth == globalStack.size()) {
                    return {};
                }
                globalStack[stackDepth++] = global;
                break;
            case 0xb4:
                if (stackDepth == 0) {
                    return {};
                }
                global = globalStack[--stackDepth];
                break;
            case 0x08:
                if (local.count < local.usages.size()) {
                    local.usages[local.count++] = value;
                }
                break;
            case 0x18: local.first = value; local.range = true; break;
            case 0x28: local.last = value; break;
            case 0xa0:
                ++depth;
                if (value == 1 && global.page == 1 && local.count > 0 &&
                    (local.usages[0] == 6 || local.usages[0] == 7)) {
                    keyboardDepth = depth;
                }
                if (value == 1 && global.page == 1 && local.count > 0 &&
                    (local.usages[0] == 4 || local.usages[0] == 5)) padDepth = depth;
                break;
            case 0xc0:
                if (!depth) {
                    return {};
                }
                if (depth == keyboardDepth) {
                    keyboardDepth = 0;
                }
                if (depth == padDepth) padDepth = 0;
                --depth;
                break;
            case 0x80: {
                // All input fields contribute to the offset within their report ID.
                auto& start = offsets[global.reportId];
                if (global.width > maxReportBits || global.count > maxReportBits ||
                    start + global.width * global.count > maxReportBits) {
                    return {};
                }
                if (keyboardDepth && global.page == 7 && !(value & 1) &&
                    global.width > 0 && global.width <= 16 && global.count > 0) {
                    const auto width = static_cast<uint8_t>(global.width);
                    const auto count = static_cast<uint16_t>(global.count);
                    if (!(value & 2) || (local.range && local.first <= local.last && local.last <= 255)) {
                        if (result.size == result.fields.size()) {
                            return {};
                        }
                        const bool bitmap = (value & 2) != 0;
                        const auto first = static_cast<uint16_t>(bitmap ? local.first : 0);
                        const auto length = bitmap && count > local.last - first + 1 ?
                                            static_cast<uint16_t>(local.last - first + 1) : count;
                        result.fields[result.size++] = {start, length, first, width, global.reportId, bitmap};
                    } else {
                        for (size_t i = 0; i < local.count && i < count; ++i) {
                            if (!keyForUsage(local.usages[i])) {
                                continue;
                            }
                            if (result.size == result.fields.size()) {
                                return {};
                            }
                            result.fields[result.size++] = {
                                static_cast<uint16_t>(start + width * i), 1,
                                static_cast<uint16_t>(local.usages[i]), width, global.reportId, true};
                        }
                    }
                }
                if (pad && padDepth && (value & 3) == 2 && global.width && global.width <= 16) {
                    for (unsigned i = 0; i < global.count; ++i) {
                        uint32_t usage = i < local.count ? local.usages[i] :
                            (local.range && local.first <= local.last && i <= local.last - local.first ?
                             local.first + i : 0);
                        if (usage <= 0xffff) usage |= global.page << 16;
                        const bool supported =
                            (usage >= 0x90001 && usage <= 0x90018) ||
                            usage == 0x10030 || usage == 0x10031 || usage == 0x10039 ||
                            (usage >= 0x10090 && usage <= 0x10093) || usage == 0x60020;
                        if (usage == 0x9000a) pad->extendedButtons = true;
                        if (!supported || pad->size == pad->fields.size()) continue;
                        pad->fields[pad->size++] = {
                            static_cast<uint16_t>(start + i * global.width), static_cast<uint8_t>(global.width),
                            global.reportId, usage, global.minimum, global.maximum,
                        };
                    }
                }
                start += global.width * global.count;
                break;
            }
            default: break;
        }
        if ((item & 0x0c) == 0) {
            local = {};
        }
    }
    if (complete) *complete = depth == 0 && stackDepth == 0;
    return depth == 0 ? result : KeyboardLayout{};
}

KeyboardLayout parseKeyboard(const uint8_t* descriptor, size_t size)
{
    return parseDescriptor(descriptor, size, nullptr);
}

GamepadLayout parseGamepad(const uint8_t* descriptor, size_t size)
{
    GamepadLayout pad;
    bool complete = false;
    pad.reportIds = parseDescriptor(descriptor, size, &pad, &complete).reportIds;
    return complete ? pad : GamepadLayout{};
}

bool GamepadLayout::decode(const uint8_t* data, size_t length, uint8_t& id, uint16_t& keys, int& battery) const
{
    if (!length) return false;
    id = reportIds ? *data++ : 0;
    length -= reportIds;
    keys = 0;
    battery = -1;
    bool matched = false;
    for (size_t i = 0; i < size; ++i) {
        const auto& field = fields[i];
        if (field.report != id) continue;
        if (field.offset + field.width > length * 8) return false;
        matched = true;
        const uint32_t raw = bits(data, field.offset, field.width);
        const int32_t value = field.minimum < 0 ? signedValue(raw, field.width) : raw;
        const int64_t span = int64_t(field.maximum) - field.minimum;
        if (field.usage >> 16 == 9 && value) keys |= buttonKey(field.usage & 0xffff, extendedButtons);
        switch (field.usage) {
        case 0x10039: {
            constexpr uint16_t direction[] = {Up, Up | Right, Right, Down | Right,
                                              Down, Down | Left, Left, Up | Left};
            const uint64_t hat = int64_t(value) - field.minimum;
            if (hat < std::size(direction) && value <= field.maximum) keys |= direction[hat];
            break;
        }
        case 0x10030:
        case 0x10031:
            if (span > 0 && value < field.minimum + span / 4)
                keys |= field.usage == 0x10030 ? Left : Up;
            if (span > 0 && value > field.maximum - span / 4)
                keys |= field.usage == 0x10030 ? Right : Down;
            break;
        case 0x10090: if (value) keys |= Up; break;
        case 0x10091: if (value) keys |= Down; break;
        case 0x10092: if (value) keys |= Right; break;
        case 0x10093: if (value) keys |= Left; break;
        case 0x60020:
            if (span > 0 && value >= field.minimum && value <= field.maximum)
                battery = (int64_t(value) - field.minimum) * 100 / span;
            break;
        }
    }
    return matched;
}

bool KeyboardLayout::decode(const uint8_t* data, size_t length, uint8_t& id, uint16_t& held) const
{
    if (length == 0) {
        return false;
    }
    id = 0;
    held = 0;
    if (reportIds) {
        id = *data++;
        --length;
    }
    bool matched = false;
    for (size_t i = 0; i < size; ++i) {
        const auto& field = fields[i];
        if (field.reportId != id) {
            continue;
        }
        if (field.offset + uint32_t(field.count) * field.width > length * 8) {
            return false;
        }
        matched = true;
        for (unsigned j = 0; j < field.count; ++j) {
            const uint32_t value = bits(data, field.offset + j * field.width, field.width);
            if (field.bitmap) {
                if (value) {
                    held |= keyForUsage(field.firstUsage + j);
                }
            } else {
                if (value >= 1 && value <= 3) {
                    return false;
                }
                held |= keyForUsage(value);
            }
        }
    }
    return matched;
}

bool decodeBootKeyboard(const uint8_t* data, size_t length, uint16_t& held)
{
    if (length < 8) {
        return false;
    }
    held = data[0] ? Other : 0;
    for (size_t i = 2; i < 8; ++i) {
        if (data[i] >= 1 && data[i] <= 3) {
            return false;
        }
        held |= keyForUsage(data[i]);
    }
    return true;
}

}
