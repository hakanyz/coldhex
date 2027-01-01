#pragma once

#include "ChipAccess.h"
#include "DebugProbe.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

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
    // Only for UnderReset and chips that take it: false when pulling the reset pin had no effect, most often because it
    // is not wired. The chip was then restarted through the debug port instead.
    bool resetPinWorks = false;
};

// A Cortex-M chip behind a debug probe. Only uses what ARM defines for every Cortex-M; what is
// special about the way to a chip comes in ChipAccess.
class ArmTarget {
public:
    explicit ArmTarget(DebugProbe& probe, ChipAccess access = {}) : m_probe(probe), m_access(std::move(access)) {}
    ~ArmTarget();
    ArmTarget(const ArmTarget&) = delete;
    ArmTarget& operator=(const ArmTarget&) = delete;

    ConnectReport connect(ConnectMode mode);
    // Ends the debug session. The program runs on, unless leaveHalted() was called or the chip was
    // already in the hands of a debugger when a Normal connect found it: then nothing changes.
    void disconnect();
    // Keeps the chip stopped after disconnect(), until the next reset.
    void leaveHalted() { m_leaveAsIs = true; }

    bool isHalted();
    void halt();
    void run();
    // Waits until the chip stops by itself (at a breakpoint or in a fault). `what` is the error text.
    void waitForHalt(const char* what, std::chrono::milliseconds timeout = std::chrono::milliseconds(1000));
    // Stops the chip when its program crashes, instead of letting it run into its fault handler.
    // Ends with disconnect() and reset().
    void catchFaults();
    // Core registers while the chip is halted: 0 to 12, 13 = SP, 14 = LR, 15 = PC, 16 = xPSR.
    uint32_t readRegister(int number);
    void writeRegister(int number, uint32_t value);
    struct RegisterValue {
        int number;
        uint32_t value;
    };
    void writeRegisters(const std::vector<RegisterValue>& registers);
    // Restart through the debug port; needs no reset pin.
    void reset();
    void resetAndHalt();

    DebugProbe& probe() { return m_probe; }
    const ChipAccess& access() const { return m_access; }

    static std::string coreName(uint32_t cpuId);

private:
    void attach();
    void keepAwake(bool on);
    void apply(const std::vector<ChipAccess::Change>& changes);
    void enableDebug();
    void changeCatches(uint32_t set, uint32_t clear);
    // Makes the chip stop after its next restart, and takes that back.
    void armStop();
    void disarmStop();
    bool setBreakpoint(uint32_t address);
    void leaveLockup();
    void requestSystemReset();
    void waitForBootProgram();
    void writePorts(const std::vector<ChipAccess::PortWrite>& writes);
    void openMailbox();
    bool portIsOpen();
    void stopAfterBootProgram();
    bool resetPinHoldsChip();
    void waitForRegisterTransfer();
    // Reads DHCSR, also while a restarting chip does not answer for a moment.
    uint32_t readStatusPatiently(std::chrono::steady_clock::time_point end);

    DebugProbe& m_probe;
    ChipAccess m_access;
    bool m_connected = false;
    bool m_breakpointSet = false;
    bool m_leaveAsIs = false;
};

}  // namespace native
