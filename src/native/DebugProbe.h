#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// ColdHex's own probe drivers, written in plain C++17 (no Qt, no third-party library).
//
//   UsbPipe      moves bytes to and from the probe
//   DebugProbe   speaks the language of one probe family (ST-Link, CMSIS-DAP)
//   ArmTarget    connects to, halts and resets a Cortex-M chip through any DebugProbe
//   ReadProtection   locks and unlocks the read-out protection of a chip
//   FlashProgrammer  erases, writes and verifies its flash with a FlashAlgorithm (.FLM file)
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
        Protocol,     // an answer that makes no sense
        Flash,        // the flash could not be erased or written
        Mismatch,     // the chip holds other data than expected
        Protected,    // the read-out protection of the chip forbids it
        Cancelled     // stopped by the user
    };

    ProbeError(Kind kind, const std::string& text) : std::runtime_error(text), m_kind(kind) {}
    Kind kind() const { return m_kind; }

private:
    Kind m_kind;
};

// The way into the memory of a chip: one of the access ports of its debug port.
struct MemoryPort {
    uint8_t number = 0;
    bool trustZone = false;  // an ARMv8-M core, where every access is either secure or not
    uint32_t address = 0;    // chips with the newer debug port (ADIv6) have addresses instead of numbers

    bool operator==(const MemoryPort& other) const {
        return number == other.number && trustZone == other.trustZone && address == other.address;
    }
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

    // For chips that share one SWD wire: the number attach() has to call. 0 = a chip of its own.
    virtual void useTarget(uint32_t targetSelect) {
        if (targetSelect != 0) throw ProbeError(ProbeError::Kind::Unsupported, "this chip needs a CMSIS-DAP probe; this probe cannot address it");
    }
    // Resets the chip while SWDIO and SWCLK are high, where the probe can do that; otherwise only
    // the reset pin is used.
    virtual void resetWithLinesHigh();

    // Drives the reset pin (nRST): true holds the chip in reset. Works before attach() too.
    virtual void setReset(bool asserted) = 0;

    virtual uint32_t readDp(uint8_t address) = 0;
    virtual void writeDp(uint8_t address, uint32_t value) = 0;
    virtual uint32_t readAp(uint8_t ap, uint8_t address) = 0;
    virtual void writeAp(uint8_t ap, uint8_t address, uint32_t value) = 0;

    // The port for all memory accesses that follow. Without it, port 0 is used.
    virtual void useMemoryPort(const MemoryPort&) {}

    // Memory of the chip in 32-bit words. Addresses are multiples of 4.
    virtual void readMemory(uint32_t address, uint32_t* words, size_t count) = 0;
    virtual void writeMemory(uint32_t address, const uint32_t* words, size_t count) = 0;

    // One 16-bit access. The option bytes of some chips take nothing else. The address is even.
    virtual void writeHalfword(uint32_t address, uint16_t value) = 0;

    // Single words anywhere in memory, strictly in this order. A probe that can send several at once
    // overrides this. Returns the values of the reads.
    struct WordAccess {
        uint32_t address;
        bool write;
        uint32_t value;  // for writes
    };
    virtual std::vector<uint32_t> accessWords(const std::vector<WordAccess>& accesses) {
        std::vector<uint32_t> values;
        for (const WordAccess& access : accesses) {
            if (access.write) writeWord(access.address, access.value);
            else values.push_back(readWord(access.address));
        }
        return values;
    }

    uint32_t readWord(uint32_t address) {
        uint32_t value = 0;
        readMemory(address, &value, 1);
        return value;
    }
    void writeWord(uint32_t address, uint32_t value) { writeMemory(address, &value, 1); }
};

inline void DebugProbe::resetWithLinesHigh() {
    setReset(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    setReset(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

}  // namespace native
