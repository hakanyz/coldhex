#include "StLinkProbe.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <thread>

namespace native {
namespace {

constexpr size_t kCommandSize = 16;        // every command is padded to this size
constexpr uint8_t kStatusOk = 0x80;
constexpr uint8_t kStatusApWait = 0x10;
constexpr uint8_t kStatusDpWait = 0x14;
constexpr uint16_t kDebugPort = 0xFFFF;    // "port" that means the DP; any other is an AP number
constexpr uint32_t kAddressWindow = 1024;  // the chip counts addresses up only inside such a block

constexpr uint8_t GET_VERSION = 0xF1;
constexpr uint8_t DEBUG = 0xF2;
constexpr uint8_t DFU = 0xF3;
constexpr uint8_t SWIM = 0xF4;
constexpr uint8_t GET_MODE = 0xF5;
constexpr uint8_t GET_VOLTAGE = 0xF7;
constexpr uint8_t GET_VERSION_V3 = 0xFB;

// The byte after DEBUG.
constexpr uint8_t READ_MEMORY_32 = 0x07;
constexpr uint8_t WRITE_MEMORY_32 = 0x08;
constexpr uint8_t DEBUG_EXIT = 0x21;
constexpr uint8_t DEBUG_ENTER = 0x30;
constexpr uint8_t DRIVE_NRST = 0x3C;
constexpr uint8_t LAST_MEMORY_STATUS = 0x3E;
constexpr uint8_t SWD_SPEED = 0x43;
constexpr uint8_t READ_DAP_REGISTER = 0x45;
constexpr uint8_t WRITE_DAP_REGISTER = 0x46;
constexpr uint8_t WRITE_MEMORY_16 = 0x48;
constexpr uint8_t OPEN_AP = 0x4B;
constexpr uint8_t SPEED_V3 = 0x61;
constexpr uint8_t GET_SPEEDS_V3 = 0x62;
constexpr uint8_t ENTER_SWD = 0xA3;

struct SpeedStep {
    uint32_t khz;
    uint8_t delay;
};
// SWD clocks of the ST-Link V2 and the delay value that selects each.
constexpr SpeedStep kSpeedsV2[] = {{4000, 0}, {1800, 1}, {1200, 2}, {950, 3},  {650, 5},  {480, 7},
                                   {400, 9},  {360, 10}, {240, 15}, {150, 25}, {125, 31}, {100, 40}};

uint8_t byteOf(uint32_t value, int index) {
    return uint8_t(value >> (8 * index));
}

uint32_t wordAt(const std::vector<uint8_t>& data, size_t offset) {
    return uint32_t(data[offset]) | uint32_t(data[offset + 1]) << 8 | uint32_t(data[offset + 2]) << 16
           | uint32_t(data[offset + 3]) << 24;
}

}  // namespace

StLinkProbe::StLinkProbe(std::unique_ptr<UsbPipe> pipe) : m_pipe(std::move(pipe)) {
    const Bytes version = exchange({GET_VERSION}, 6);
    const int packed = version[0] << 8 | version[1];
    m_hardware = packed >> 12;
    m_debugVersion = (packed >> 6) & 0x3F;
    if (m_hardware >= 3) m_debugVersion = exchange({GET_VERSION_V3}, 12)[2];

    // 24 is the first V2 firmware with direct access to the debug registers.
    if (m_hardware < 3 && m_debugVersion < 24) {
        throw ProbeError(ProbeError::Kind::Unsupported,
                         "the firmware of the ST-Link (" + firmware() + ") is too old; update it with ST's ST-LinkUpgrade");
    }
    leaveCurrentMode();
}

StLinkProbe::~StLinkProbe() {
    try {
        detach();
    } catch (const ProbeError&) {
        // Unplugged: nothing left to clean up.
    }
}

std::string StLinkProbe::name() const {
    return m_hardware >= 3 ? "ST-Link V3" : "ST-Link V2";
}

std::string StLinkProbe::firmware() const {
    return "V" + std::to_string(m_hardware) + "J" + std::to_string(m_debugVersion);
}

StLinkProbe::Bytes StLinkProbe::exchange(const Bytes& command, size_t answerSize) {
    Bytes padded = command;
    padded.resize(kCommandSize, 0);
    m_pipe->write(padded.data(), padded.size());

    Bytes answer(answerSize);
    size_t got = 0;
    while (got < answerSize) {
        const size_t part = m_pipe->read(answer.data() + got, answerSize - got);
        if (part == 0) throw ProbeError(ProbeError::Kind::Usb, "the ST-Link sent an incomplete answer");
        got += part;
    }
    return answer;
}

ProbeError StLinkProbe::statusError(uint8_t status) {
    using Kind = ProbeError::Kind;
    switch (status) {
    case 0x05: return {Kind::NoTarget, "no chip is connected, or the ST-Link refuses a chip that is not from ST"};
    case 0x09: return {Kind::NoTarget, "the chip does not answer on SWD (no ID code)"};
    case 0x0B: return {Kind::NoTarget, "the debug port of the chip cannot be powered up"};
    case kStatusApWait:
    case kStatusDpWait: return {Kind::Wait, "the chip stayed busy"};
    case 0x0A: return {Kind::Fault, "the address does not fit the access size"};
    case 0x0C:
    case 0x0D: return {Kind::Fault, "the chip did not take the written value"};
    case 0x11:
    case 0x15:
    case 0x18:
    case 0x19: return {Kind::Fault, "the chip refused the access"};
    case 0x1D: return {Kind::Fault, "the chip has no such access port"};
    case 0x41: return {Kind::Unsupported, "the ST-Link does not support this speed"};
    case 0x42: return {Kind::Unsupported, "the ST-Link does not know this command; its firmware may be too old"};
    default: break;
    }
    char text[64];
    std::snprintf(text, sizeof(text), "the ST-Link reports error 0x%02X", status);
    return {Kind::Protocol, text};
}

StLinkProbe::Bytes StLinkProbe::debugCommand(const Bytes& command, size_t answerSize) {
    for (int attempt = 0;; ++attempt) {
        Bytes answer = exchange(command, answerSize);
        if (answer[0] == kStatusOk) return answer;
        const bool busy = answer[0] == kStatusApWait || answer[0] == kStatusDpWait;
        if (!busy || attempt == 10) throw statusError(answer[0]);
        std::this_thread::sleep_for(std::chrono::milliseconds(1 << std::min(attempt, 6)));
    }
}

void StLinkProbe::leaveCurrentMode() {
    switch (exchange({GET_MODE}, 2)[0]) {
    case 0: exchange({DFU, 0x07}, 0); break;
    case 2: exchange({DEBUG, DEBUG_EXIT}, 0); break;
    case 3: exchange({SWIM, 0x01}, 0); break;
    default: break;
    }
}

std::optional<double> StLinkProbe::targetVoltage() {
    const Bytes answer = exchange({GET_VOLTAGE}, 8);
    const uint32_t reference = wordAt(answer, 0);  // a known 1.2 V, measured with the same converter
    const uint32_t target = wordAt(answer, 4);     // half of the target voltage
    if (reference == 0) return std::nullopt;
    return 2.0 * 1.2 * target / reference;
}

uint32_t StLinkProbe::setSpeed(uint32_t khz) {
    if (m_hardware >= 3) {
        // The V3 tells which clocks it has: a count at byte 8, then the list, fastest first.
        const Bytes answer = debugCommand({DEBUG, GET_SPEEDS_V3, 0}, 52);
        const size_t count = std::min<size_t>(wordAt(answer, 8), 10);
        uint32_t chosen = 0;
        uint32_t slowest = 0;
        for (size_t i = 0; i < count; ++i) {
            const uint32_t speed = wordAt(answer, 12 + 4 * i);
            if (speed <= khz) chosen = std::max(chosen, speed);
            slowest = slowest == 0 ? speed : std::min(slowest, speed);
        }
        if (chosen == 0) chosen = slowest;
        debugCommand({DEBUG, SPEED_V3, 0, 0, byteOf(chosen, 0), byteOf(chosen, 1), byteOf(chosen, 2), byteOf(chosen, 3)}, 8);
        return m_speedKhz = chosen;
    }

    SpeedStep step = kSpeedsV2[std::size(kSpeedsV2) - 1];
    for (const SpeedStep& s : kSpeedsV2) {
        if (s.khz <= khz) {
            step = s;
            break;
        }
    }
    debugCommand({DEBUG, SWD_SPEED, step.delay}, 2);
    return m_speedKhz = step.khz;
}

void StLinkProbe::attach() {
    leaveCurrentMode();
    m_openPorts.clear();
    setSpeed(m_speedKhz);
    debugCommand({DEBUG, DEBUG_ENTER, ENTER_SWD, 0}, 2);
    m_attached = true;
}

void StLinkProbe::detach() {
    if (!m_attached) return;
    m_attached = false;
    m_openPorts.clear();
    exchange({DEBUG, DEBUG_EXIT}, 0);
}

void StLinkProbe::setReset(bool asserted) {
    debugCommand({DEBUG, DRIVE_NRST, uint8_t(asserted ? 0x00 : 0x01)}, 2);
}

void StLinkProbe::openAccessPort(uint8_t ap) {
    if (std::find(m_openPorts.begin(), m_openPorts.end(), ap) != m_openPorts.end()) return;
    if (m_hardware < 3 && m_debugVersion < 28) {
        // Older firmware opens port 0 by itself and knows no other.
        if (ap != 0) {
            throw ProbeError(ProbeError::Kind::Unsupported,
                             "this chip needs a newer ST-Link firmware (V2J28 or later); update it with ST's ST-LinkUpgrade");
        }
    } else {
        debugCommand({DEBUG, OPEN_AP, ap}, 2);
    }
    m_openPorts.push_back(ap);
}

uint32_t StLinkProbe::readRegister(uint16_t port, uint8_t address) {
    return wordAt(debugCommand({DEBUG, READ_DAP_REGISTER, uint8_t(port), uint8_t(port >> 8), address, 0}, 8), 4);
}

void StLinkProbe::writeRegister(uint16_t port, uint8_t address, uint32_t value) {
    debugCommand({DEBUG, WRITE_DAP_REGISTER, uint8_t(port), uint8_t(port >> 8), address, 0, byteOf(value, 0),
                  byteOf(value, 1), byteOf(value, 2), byteOf(value, 3)}, 2);
}

uint32_t StLinkProbe::readDp(uint8_t address) { return readRegister(kDebugPort, address); }
void StLinkProbe::writeDp(uint8_t address, uint32_t value) { writeRegister(kDebugPort, address, value); }

uint32_t StLinkProbe::readAp(uint8_t ap, uint8_t address) {
    openAccessPort(ap);
    return readRegister(ap, address);
}

void StLinkProbe::writeAp(uint8_t ap, uint8_t address, uint32_t value) {
    openAccessPort(ap);
    writeRegister(ap, address, value);
}

void StLinkProbe::useMemoryPort(const MemoryPort& port) {
    if (port.address != 0) {
        throw ProbeError(ProbeError::Kind::Unsupported, "an ST-Link cannot reach this chip; it needs a CMSIS-DAP probe");
    }
    m_memoryPort = port.number;
}

void StLinkProbe::clearStickyErrors() {
    // Without this every later access fails too; old firmware does not do it by itself.
    try {
        writeRegister(kDebugPort, 0x00, 0x1E);
    } catch (const ProbeError&) {
        // The first error is the one worth reporting.
    }
}

// Memory commands carry no status of their own: it has to be asked for afterwards.
void StLinkProbe::checkMemoryAccess() {
    const uint8_t status = exchange({DEBUG, LAST_MEMORY_STATUS}, 12)[0];
    if (status == kStatusOk) return;
    clearStickyErrors();
    throw statusError(status);
}

void StLinkProbe::readMemory(uint32_t address, uint32_t* words, size_t count) {
    openAccessPort(m_memoryPort);
    while (count > 0) {
        const size_t part = std::min<size_t>(count, (kAddressWindow - address % kAddressWindow) / 4);
        const uint32_t size = uint32_t(part * 4);
        const Bytes data = exchange({DEBUG, READ_MEMORY_32, byteOf(address, 0), byteOf(address, 1), byteOf(address, 2),
                                     byteOf(address, 3), byteOf(size, 0), byteOf(size, 1), m_memoryPort}, size);
        checkMemoryAccess();
        for (size_t i = 0; i < part; ++i) words[i] = wordAt(data, 4 * i);
        words += part;
        count -= part;
        address += size;
    }
}

void StLinkProbe::writeMemory(uint32_t address, const uint32_t* words, size_t count) {
    openAccessPort(m_memoryPort);
    while (count > 0) {
        const size_t part = std::min<size_t>(count, (kAddressWindow - address % kAddressWindow) / 4);
        const uint32_t size = uint32_t(part * 4);
        Bytes data(size);
        for (size_t i = 0; i < size; ++i) data[i] = byteOf(words[i / 4], int(i % 4));
        exchange({DEBUG, WRITE_MEMORY_32, byteOf(address, 0), byteOf(address, 1), byteOf(address, 2), byteOf(address, 3),
                  byteOf(size, 0), byteOf(size, 1), m_memoryPort}, 0);
        m_pipe->write(data.data(), data.size());
        checkMemoryAccess();
        words += part;
        count -= part;
        address += size;
    }
}

void StLinkProbe::writeHalfword(uint32_t address, uint16_t value) {
    if (m_hardware < 3 && m_debugVersion < 26) {
        throw ProbeError(ProbeError::Kind::Unsupported,
                         "this needs a newer ST-Link firmware (V2J26 or later); update it with ST's ST-LinkUpgrade");
    }
    openAccessPort(m_memoryPort);
    exchange({DEBUG, WRITE_MEMORY_16, byteOf(address, 0), byteOf(address, 1), byteOf(address, 2), byteOf(address, 3), 2, 0, m_memoryPort}, 0);
    const uint8_t data[2] = {byteOf(value, 0), byteOf(value, 1)};
    m_pipe->write(data, sizeof(data));
    checkMemoryAccess();
}

}  // namespace native
