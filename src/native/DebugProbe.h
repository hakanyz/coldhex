#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

// ColdHex's own probe drivers, written in plain C++17 (no Qt, no third-party library).
//
//   UsbPipe      moves bytes to and from the probe
//   DebugProbe   speaks the language of one probe family (ST-Link, CMSIS-DAP)
//   ArmTarget    connects to, halts and resets a Cortex-M chip through any DebugProbe
//
// Failures are reported by throwing ProbeError.
namespace native {

class ProbeError : public std::runtime_error {
public:
    enum class Kind {
        Usb,          // the probe itself does not answer
        NoTarget,     // the probe works, but no chip answers on SWD
        Wait,         // the chip asked to try again and never became ready
        Fault,        // the chip refused the access
        Timeout,      // the chip did not reach the expected state in time
        Unsupported,  // the probe or its firmware cannot do this
        Protocol      // an answer that makes no sense
    };

    ProbeError(Kind kind, const std::string& text) : std::runtime_error(text), m_kind(kind) {}
    Kind kind() const { return m_kind; }

private:
    Kind m_kind;
};

// One debug probe that is open. Register addresses are the byte offsets of the ARM Debug
// Interface specification (DP: 0x0, 0x4, 0x8, 0xC; AP: 0x00 to 0xFC).
class DebugProbe {
public:
    virtual ~DebugProbe() = default;

    virtual std::string name() const = 0;
    virtual std::string firmware() const = 0;
    // Voltage on the target's supply pin; empty when the probe cannot measure it.
    virtual std::optional<double> targetVoltage() = 0;

    // Picks the closest supported SWD clock that is not above the wanted one; returns it in kHz
    // (or the wanted value when the probe does not tell).
    virtual uint32_t setSpeed(uint32_t khz) = 0;

    // Starts SWD and powers up the debug port. Throws NoTarget when no chip answers.
    virtual void attach() = 0;
    virtual void detach() = 0;

    // Drives the reset pin (nRST): true holds the chip in reset. Works before attach() too.
    virtual void setReset(bool asserted) = 0;

    virtual uint32_t readDp(uint8_t address) = 0;
    virtual void writeDp(uint8_t address, uint32_t value) = 0;
    virtual uint32_t readAp(uint8_t ap, uint8_t address) = 0;
    virtual void writeAp(uint8_t ap, uint8_t address, uint32_t value) = 0;

    // Memory of the chip in 32-bit words, through access port 0. Addresses are multiples of 4.
    virtual void readMemory(uint32_t address, uint32_t* words, size_t count) = 0;
    virtual void writeMemory(uint32_t address, const uint32_t* words, size_t count) = 0;

    uint32_t readWord(uint32_t address) {
        uint32_t value = 0;
        readMemory(address, &value, 1);
        return value;
    }
    void writeWord(uint32_t address, uint32_t value) { writeMemory(address, &value, 1); }
};

}  // namespace native
