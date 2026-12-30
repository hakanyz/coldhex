#pragma once

#include "DebugProbe.h"

#include <chrono>
#include <optional>
#include <string>

namespace native {

enum class ConnectMode {
    Normal,     // the program on the chip keeps running
    UnderReset  // the chip stops before the first instruction of its program
};

struct ConnectReport {
    uint32_t debugPortId = 0;  // DPIDR of the ARM debug port
    uint32_t cpuId = 0;        // CPUID register: which Cortex-M it is
    std::string core;          // "Cortex-M4 r0p1"
    bool halted = false;
    // Only for UnderReset: false when pulling the reset pin had no effect, most often because it
    // is not wired. The chip was then restarted through the debug port instead.
    bool resetPinWorks = false;
};

// A Cortex-M chip behind a debug probe. Only uses what ARM defines for every Cortex-M, so it needs
// no data about the chip.
class ArmTarget {
public:
    explicit ArmTarget(DebugProbe& probe) : m_probe(probe) {}
    ~ArmTarget();
    ArmTarget(const ArmTarget&) = delete;
    ArmTarget& operator=(const ArmTarget&) = delete;

    ConnectReport connect(ConnectMode mode);
    // Lets the program run and ends the debug session.
    void disconnect();

    bool isHalted();
    void halt();
    void run();
    // Restart through the debug port; needs no reset pin.
    void reset();
    void resetAndHalt();

    DebugProbe& probe() { return m_probe; }

    static std::string coreName(uint32_t cpuId);

private:
    void enableDebug();
    void setResetCatch(bool enabled);
    void requestSystemReset();
    bool resetPinHoldsChip();
    void waitForHalt(const char* what);
    // Reads DHCSR, also while a restarting chip does not answer for a moment.
    uint32_t readStatusPatiently(std::chrono::steady_clock::time_point end);

    DebugProbe& m_probe;
    bool m_connected = false;
};

}  // namespace native
