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
        m_probe.attach();
        m_connected = true;
        // Somebody left the chip in debug mode, most likely stopped on purpose.
        m_leaveAsIs = (m_probe.readWord(DHCSR) & C_DEBUGEN) != 0;
        enableDebug();
    } else {
        m_leaveAsIs = false;
        {
            ResetHold hold(m_probe);
            std::this_thread::sleep_for(kResetSettle);
            m_probe.attach();
            m_connected = true;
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
        changeCatches(0, VC_CORERESET | VC_HARDERR);
        // No halt request and debugging off: the program runs.
        if (!m_leaveAsIs) m_probe.writeWord(DHCSR, DHCSR_KEY);
    } catch (const ProbeError&) {
        // The chip no longer answers. The probe still has to be released.
    }
    m_probe.detach();
}

void ArmTarget::enableDebug() {
    const uint32_t status = m_probe.readWord(DHCSR);
    if ((status & C_DEBUGEN) == 0) m_probe.writeWord(DHCSR, DHCSR_KEY | C_DEBUGEN);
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
        m_probe.writeWord(AIRCR, RESET_REQUEST);
    } catch (const ProbeError& error) {
        // Some chips restart before they confirm the write. A lost probe is a real error.
        if (error.kind() == ProbeError::Kind::Usb) throw;
    }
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
    changeCatches(0, VC_CORERESET | VC_HARDERR);
    // A chip that is halted now would stay halted after the restart.
    run();
    m_probe.readWord(DHCSR);  // clears S_RESET_ST
    requestSystemReset();
    const auto end = Clock::now() + kHaltTimeout;
    if ((readStatusPatiently(end) & S_RESET_ST) == 0) {
        throw ProbeError(ProbeError::Kind::Timeout, "the chip did not restart");
    }
}

void ArmTarget::resetAndHalt() {
    m_leaveAsIs = false;
    enableDebug();
    changeCatches(VC_CORERESET, 0);
    m_probe.readWord(DHCSR);  // clears S_RESET_ST
    requestSystemReset();
    waitForHalt("the chip did not stop after the reset");
    changeCatches(0, VC_CORERESET);
}

}  // namespace native
