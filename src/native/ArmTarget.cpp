#include "ArmTarget.h"

#include <cstdio>
#include <thread>

namespace native {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// Registers every Cortex-M has at the same place (ARM Architecture Reference Manual).
constexpr uint32_t CPUID = 0xE000ED00;
constexpr uint32_t AIRCR = 0xE000ED0C;
constexpr uint32_t DHCSR = 0xE000EDF0;
constexpr uint32_t DCRSR = 0xE000EDF4;  // selects a core register
constexpr uint32_t DCRDR = 0xE000EDF8;  // its value
constexpr uint32_t DEMCR = 0xE000EDFC;

constexpr uint32_t DHCSR_KEY = 0xA05F0000;
constexpr uint32_t C_DEBUGEN = 1u << 0;
constexpr uint32_t C_HALT = 1u << 1;
constexpr uint32_t S_REGRDY = 1u << 16;
constexpr uint32_t S_HALT = 1u << 17;
constexpr uint32_t S_LOCKUP = 1u << 19;
constexpr uint32_t REGISTER_WRITE = 1u << 16;
constexpr uint32_t S_RESET_ST = 1u << 25;  // "was in reset since the last read"
constexpr uint32_t VC_CORERESET = 1u << 0;
constexpr uint32_t VC_HARDERR = 1u << 10;
constexpr uint32_t RESET_REQUEST = 0x05FA0004;
constexpr uint32_t CORE_RESET_REQUEST = 0x05FA0003;  // only the core, and forget active exceptions
constexpr uint32_t FP_CTRL = 0xE0002000;   // the breakpoint unit
constexpr uint32_t FP_COMP0 = 0xE0002008;  // its first breakpoint
constexpr uint32_t FP_ON = 3;
constexpr uint32_t FP_OFF = 2;

constexpr uint8_t AP_CSW = 0x00;
constexpr uint8_t AP_IDR = 0xFC;
constexpr uint32_t CSW_DEVICE_EN = 1u << 6;  // the chip lets the debugger through this port
constexpr int PRIMASK = 20;                  // and CONTROL, in one register of the debug interface
constexpr int MSPLIM = 28;                   // ARMv8-M: the limit of the stack

constexpr milliseconds kHaltTimeout{1000};
constexpr milliseconds kResetSettle{10};

// Holds the chip in reset and lets go of the pin in every case, also when an error is thrown.
// A pin that stays low would make the chip look dead to every other tool.
class ResetHold {
public:
    explicit ResetHold(DebugProbe& probe) : m_probe(probe) { m_probe.setReset(true); }
    ~ResetHold() {
        if (!m_held) return;
        try {
            m_probe.setReset(false);
        } catch (const ProbeError&) {
            // The probe is gone; there is nothing more to do.
        }
    }
    ResetHold(const ResetHold&) = delete;
    ResetHold& operator=(const ResetHold&) = delete;
    void release() {
        m_probe.setReset(false);
        m_held = false;
    }

private:
    DebugProbe& m_probe;
    bool m_held = true;
};

}  // namespace

ArmTarget::~ArmTarget() {
    try {
        disconnect();
    } catch (const ProbeError&) {
        // The chip or the probe is gone.
    }
}

std::string ArmTarget::coreName(uint32_t cpuId) {
    const char* name = nullptr;
    switch ((cpuId >> 4) & 0xFFF) {
    case 0xC20: name = "Cortex-M0"; break;
    case 0xC60: name = "Cortex-M0+"; break;
    case 0xC21: name = "Cortex-M1"; break;
    case 0xC23: name = "Cortex-M3"; break;
    case 0xC24: name = "Cortex-M4"; break;
    case 0xC27: name = "Cortex-M7"; break;
    case 0xD20: name = "Cortex-M23"; break;
    case 0xD21: name = "Cortex-M33"; break;
    case 0xD22: name = "Cortex-M55"; break;
    case 0xD23: name = "Cortex-M85"; break;
    default: break;
    }
    char text[48];
    if (name && (cpuId >> 24) == 0x41) {
        std::snprintf(text, sizeof(text), "%s r%up%u", name, unsigned(cpuId >> 20) & 0xF, unsigned(cpuId) & 0xF);
    } else {
        std::snprintf(text, sizeof(text), "unknown core (CPUID 0x%08X)", unsigned(cpuId));
    }
    return text;
}

ConnectReport ArmTarget::connect(ConnectMode mode) {
    ConnectReport report;
    if (mode == ConnectMode::Normal) {
        attach();
        // Somebody left the chip in debug mode, most likely stopped on purpose.
        m_leaveAsIs = (m_probe.readWord(DHCSR) & C_DEBUGEN) != 0;
        enableDebug();
    } else if (m_access.resetPin != ChipAccess::ResetPin::Hold) {
        if (m_access.resetPin == ChipAccess::ResetPin::Pulse) {
            ResetHold pulse(m_probe);
            std::this_thread::sleep_for(2 * kResetSettle);
            pulse.release();
            std::this_thread::sleep_for(kResetSettle);
        }
        attach();
        resetAndHalt();
    } else {
        m_leaveAsIs = false;
        {
            ResetHold hold(m_probe);
            std::this_thread::sleep_for(kResetSettle);
            attach();
            // The catch only works with debugging switched on, so that has to come first.
            enableDebug();
            changeCatches(VC_CORERESET, 0);
            report.resetPinWorks = resetPinHoldsChip();
            hold.release();
        }
        if (!report.resetPinWorks) requestSystemReset();
        waitForHalt("the chip did not stop after the reset");
        changeCatches(0, VC_CORERESET);
    }

    report.debugPortId = m_probe.readDp(0x00);
    report.cpuId = m_probe.readWord(CPUID);
    report.core = coreName(report.cpuId);
    report.halted = isHalted();
    return report;
}

void ArmTarget::disconnect() {
    if (!m_connected) return;
    m_connected = false;
    try {
        disarmStop();
        changeCatches(0, VC_HARDERR);
        // No halt request and debugging off: the program runs.
        if (!m_leaveAsIs) {
            m_probe.writeWord(DHCSR, DHCSR_KEY);
            keepAwake(false);
            writePorts(m_access.closePorts);
        }
    } catch (const ProbeError&) {
        // The chip no longer answers. The probe still has to be released.
    }
    m_probe.detach();
}

void ArmTarget::attach() {
    m_probe.useTarget(m_access.targetSelect);
    if (m_access.openWithLinesHigh) m_probe.resetWithLinesHigh();
    m_probe.attach();
    m_connected = true;
    if (!m_access.openPorts.empty()) {
        writePorts(m_access.openPorts);
        // The way to the core needs a moment to wake up.
        const auto end = Clock::now() + milliseconds(50);
        while (m_probe.readAp(m_access.port.number, AP_IDR) == 0 && Clock::now() < end) std::this_thread::sleep_for(milliseconds(1));
    }
    if (m_access.mailboxPort) openMailbox();
    keepAwake(true);
    m_probe.useMemoryPort(m_access.port);
    apply(m_access.afterConnect);
}

void ArmTarget::apply(const std::vector<ChipAccess::Change>& changes) {
    for (const ChipAccess::Change& change : changes) {
        // Registers that are written as a whole may not be readable.
        const uint32_t kept = change.clear == 0xFFFFFFFF ? 0 : m_probe.readWord(change.address) & ~change.clear;
        m_probe.writeWord(change.address, kept | change.set);
    }
}

// Helps with programs that send the chip to sleep, but the connection also works without it. So a
// chip that refuses these accesses (held in reset, for example) is no reason to give up.
void ArmTarget::keepAwake(bool on) {
    for (const ChipAccess::Bits& bits : m_access.keepAwake) {
        try {
            m_probe.useMemoryPort({bits.port, m_access.port.trustZone});
            const uint32_t old = m_probe.readWord(bits.address);
            m_probe.writeWord(bits.address, on ? old | bits.mask : old & ~bits.mask);
        } catch (const ProbeError& error) {
            if (error.kind() == ProbeError::Kind::Usb) throw;
        }
    }
    m_probe.useMemoryPort(m_access.port);
}

void ArmTarget::enableDebug() {
    const uint32_t status = m_probe.readWord(DHCSR);
    if ((status & C_DEBUGEN) == 0) m_probe.writeWord(DHCSR, DHCSR_KEY | C_DEBUGEN);
}

void ArmTarget::waitForBootProgram() {
    if (!m_access.readyWhenNotZero) return;
    const auto end = Clock::now() + kHaltTimeout;
    for (;;) {
        try {
            if (m_probe.readWord(*m_access.readyWhenNotZero) != 0) return;
        } catch (const ProbeError& error) {
            if (error.kind() == ProbeError::Kind::Usb) throw;
        }
        if (Clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the boot program of the chip did not finish");
        std::this_thread::sleep_for(milliseconds(1));
    }
}

void ArmTarget::writePorts(const std::vector<ChipAccess::PortWrite>& writes) {
    for (const ChipAccess::PortWrite& w : writes) m_probe.writeAp(w.port, w.address, w.value);
}

bool ArmTarget::portIsOpen() {
    return (m_probe.readAp(m_access.port.number, AP_CSW) & CSW_DEVICE_EN) != 0;
}

// Asks the boot program of an NXP chip for a debug session (see "Debug mailbox" in the reference
// manuals of LPC55S6x, MCX A and MCX N). Not done without need: it would stop the program.
void ArmTarget::openMailbox() {
    constexpr uint8_t CSW = 0x00, REQUEST = 0x04, RETURN = 0x08;
    constexpr uint32_t kResync = 0x21, kStartSession = 0x07;
    if (portIsOpen()) return;
    const uint8_t port = *m_access.mailboxPort;
    const auto waitForZero = [&](uint8_t address) {
        const auto end = Clock::now() + kHaltTimeout;
        while ((m_probe.readAp(port, address) & 0xFFFF) != 0) {
            if (Clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the boot program of the chip does not answer the debugger");
            std::this_thread::sleep_for(milliseconds(10));
        }
    };
    m_probe.writeAp(port, CSW, kResync);
    std::this_thread::sleep_for(milliseconds(30));
    waitForZero(CSW);
    m_probe.writeAp(port, REQUEST, kStartSession);
    std::this_thread::sleep_for(milliseconds(30));
    waitForZero(RETURN);
    const auto end = Clock::now() + kHaltTimeout;
    while (!portIsOpen()) {
        if (Clock::now() > end) throw ProbeError(ProbeError::Kind::Protected, "the chip does not let the debugger reach its core; it may be locked");
        std::this_thread::sleep_for(milliseconds(10));
    }
}

// For chips whose boot program closes the debug port or ignores the usual ways to stop.
void ArmTarget::stopAfterBootProgram() {
    std::this_thread::sleep_for(milliseconds(*m_access.bootMilliseconds));
    const auto end = Clock::now() + 2 * kHaltTimeout;
    for (;;) {
        try {
            if (m_access.mailboxPort) openMailbox();
            m_probe.writeWord(DHCSR, DHCSR_KEY | C_DEBUGEN | C_HALT);
            if (m_probe.readWord(DHCSR) & S_HALT) break;
        } catch (const ProbeError& error) {
            if (error.kind() == ProbeError::Kind::Usb || Clock::now() > end) throw;
            try {
                attach();  // some chips lose the whole connection in a reset
            } catch (const ProbeError& again) {
                if (again.kind() == ProbeError::Kind::Usb) throw;
            }
        }
        if (Clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the chip did not stop after the reset");
        std::this_thread::sleep_for(milliseconds(10));
    }
    // The boot program may have left interrupts on and a limit for its own stack.
    writeRegister(PRIMASK, 1);
    if (m_access.port.trustZone) writeRegister(MSPLIM, 0);
}

void ArmTarget::armStop() {
    if (m_access.stopAtProgramOf) {
        // Without a program there is nothing to stop at; the vector catch is the best that is left.
        uint32_t start = 0xFFFFFFFF;
        try {
            start = m_probe.readWord(*m_access.stopAtProgramOf + 4);
        } catch (const ProbeError& error) {
            if (error.kind() != ProbeError::Kind::Fault) throw;
        }
        if (start != 0xFFFFFFFF && setBreakpoint(start & ~1u)) return;
    }
    changeCatches(VC_CORERESET, 0);
}

void ArmTarget::disarmStop() {
    if (m_breakpointSet) {
        m_probe.writeWord(FP_COMP0, 0);
        m_probe.writeWord(FP_CTRL, FP_OFF);
        m_breakpointSet = false;
    }
    changeCatches(0, VC_CORERESET);
}

// The two versions of the breakpoint unit write the address differently.
bool ArmTarget::setBreakpoint(uint32_t address) {
    const uint32_t version = m_probe.readWord(FP_CTRL) >> 28;
    uint32_t value = address | 1;
    if (version == 0) {
        if (address >= 0x20000000) return false;
        value = (address & 0x1FFFFFFC) | ((address & 2) ? 0x80000000 : 0x40000000) | 1;
    } else if (version != 1) {
        return false;
    }
    m_probe.writeWord(FP_COMP0, value);
    m_probe.writeWord(FP_CTRL, FP_ON);
    m_breakpointSet = true;
    return true;
}

// An erased Silicon Labs chip crashes before it can be stopped, and a normal restart does not help
// (Silicon Labs application note AN0062, section 3.1).
void ArmTarget::leaveLockup() {
    m_probe.writeWord(DHCSR, DHCSR_KEY | C_DEBUGEN | C_HALT);
    changeCatches(VC_CORERESET, 0);
    m_probe.writeWord(AIRCR, CORE_RESET_REQUEST);
    std::this_thread::sleep_for(kResetSettle);
}

void ArmTarget::catchFaults() {
    changeCatches(VC_HARDERR, 0);
}

void ArmTarget::changeCatches(uint32_t set, uint32_t clear) {
    const uint32_t old = m_probe.readWord(DEMCR);
    const uint32_t wanted = (old & ~clear) | set;
    if (wanted != old) m_probe.writeWord(DEMCR, wanted);
}

// Reading DHCSR clears S_RESET_ST. While the pin really holds the chip in reset, it is set again
// at once; when the pin is not wired the chip runs and the second read shows 0.
bool ArmTarget::resetPinHoldsChip() {
    m_probe.readWord(DHCSR);
    return (m_probe.readWord(DHCSR) & S_RESET_ST) != 0;
}

void ArmTarget::requestSystemReset() {
    try {
        if (m_access.restart) {
            m_probe.useMemoryPort(m_access.restart->port);
            m_probe.writeWord(m_access.restart->address, m_access.restart->value);
        } else {
            m_probe.writeWord(AIRCR, RESET_REQUEST);
        }
    } catch (const ProbeError& error) {
        // Some chips restart before they confirm the write. A lost probe is a real error.
        if (error.kind() == ProbeError::Kind::Usb) throw;
    }
    m_probe.useMemoryPort(m_access.port);
    std::this_thread::sleep_for(kResetSettle);
}

uint32_t ArmTarget::readStatusPatiently(Clock::time_point end) {
    for (;;) {
        try {
            return m_probe.readWord(DHCSR);
        } catch (const ProbeError& error) {
            if (error.kind() == ProbeError::Kind::Usb || Clock::now() > end) throw;
        }
        std::this_thread::sleep_for(milliseconds(5));
    }
}

void ArmTarget::waitForHalt(const char* what, milliseconds timeout) {
    const auto end = Clock::now() + timeout;
    for (int polls = 0;; ++polls) {
        const uint32_t status = readStatusPatiently(end);
        if (status & S_HALT) return;
        // Not at the first look: a chip that is just being stopped may still show the old state.
        if ((status & S_LOCKUP) && polls > 20) throw ProbeError(ProbeError::Kind::Fault, "the program on the chip crashed");
        if (Clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, what);
        // Short waits are common (one flash page), and sleeping can take far longer than asked.
        if (polls > 20) std::this_thread::sleep_for(milliseconds(1));
    }
}

void ArmTarget::waitForRegisterTransfer() {
    const auto end = Clock::now() + kHaltTimeout;
    while ((m_probe.readWord(DHCSR) & S_REGRDY) == 0) {
        if (Clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the chip does not give access to its registers");
    }
}

uint32_t ArmTarget::readRegister(int number) {
    m_probe.writeWord(DCRSR, uint32_t(number));
    waitForRegisterTransfer();
    return m_probe.readWord(DCRDR);
}

void ArmTarget::writeRegister(int number, uint32_t value) {
    m_probe.writeWord(DCRDR, value);
    m_probe.writeWord(DCRSR, uint32_t(number) | REGISTER_WRITE);
    waitForRegisterTransfer();
}

void ArmTarget::writeRegisters(const std::vector<RegisterValue>& registers) {
    // The chip takes each value long before the next one arrives over the debug link. Whether that
    // was so is asked after every single register; if not, all are written again one by one.
    std::vector<DebugProbe::WordAccess> accesses;
    for (const RegisterValue& r : registers) {
        accesses.push_back({DCRDR, true, r.value});
        accesses.push_back({DCRSR, true, uint32_t(r.number) | REGISTER_WRITE});
        accesses.push_back({DHCSR, false, 0});
    }
    for (uint32_t status : m_probe.accessWords(accesses)) {
        if (status & S_REGRDY) continue;
        waitForRegisterTransfer();
        for (const RegisterValue& r : registers) writeRegister(r.number, r.value);
        return;
    }
}

bool ArmTarget::isHalted() {
    return (m_probe.readWord(DHCSR) & S_HALT) != 0;
}

void ArmTarget::halt() {
    m_probe.writeWord(DHCSR, DHCSR_KEY | C_DEBUGEN | C_HALT);
    waitForHalt("the chip did not stop");
}

void ArmTarget::run() {
    m_probe.writeWord(DHCSR, DHCSR_KEY | C_DEBUGEN);
}

void ArmTarget::reset() {
    m_leaveAsIs = false;
    disarmStop();
    changeCatches(0, VC_HARDERR);
    // A chip that is halted now would stay halted after the restart.
    if (m_access.mayStayInBootProgram) {
        resetAndHalt();
        const uint32_t start = m_probe.readWord(4);
        if (start != 0xFFFFFFFF && readRegister(15) != (start & ~1u)) {
            m_probe.writeWord(0x400B0300, 4);  // SYSCTL.RESETLEVEL: leave the boot program
            try {
                m_probe.writeWord(0x400B0304, 0xE4000001);  // SYSCTL.RESETCMD
            } catch (const ProbeError& error) {
                if (error.kind() == ProbeError::Kind::Usb) throw;  // the chip restarts before it answers
            }
            std::this_thread::sleep_for(kResetSettle);
        }
        run();
        return;
    }
    run();
    apply(m_access.beforeRestart);
    m_probe.readWord(DHCSR);  // clears S_RESET_ST
    requestSystemReset();
    if (m_access.bootMilliseconds) return;  // the way to the core may be closed now; the program runs
    const auto end = Clock::now() + kHaltTimeout;
    if ((readStatusPatiently(end) & S_RESET_ST) == 0) {
        throw ProbeError(ProbeError::Kind::Timeout, "the chip did not restart");
    }
}

void ArmTarget::resetAndHalt() {
    m_leaveAsIs = false;
    enableDebug();
    apply(m_access.beforeRestart);
    if (m_access.bootMilliseconds) {
        requestSystemReset();
        stopAfterBootProgram();
        return;
    }
    armStop();
    m_probe.readWord(DHCSR);  // clears S_RESET_ST
    requestSystemReset();
    waitForBootProgram();
    const char* const what = "the chip did not stop after the reset";
    try {
        waitForHalt(what);
    } catch (const ProbeError& error) {
        if (!m_access.stopAtProgramOf || error.kind() != ProbeError::Kind::Fault) throw;
        leaveLockup();
        waitForHalt(what);
    }
    disarmStop();
}

}  // namespace native
