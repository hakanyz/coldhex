#include "ReadProtection.h"

#include <chrono>
#include <initializer_list>
#include <thread>
#include <vector>

namespace native {
namespace {

constexpr uint32_t KEY1 = 0x45670123;
constexpr uint32_t KEY2 = 0xCDEF89AB;
constexpr uint32_t OPTION_KEY1 = 0x08192A3B;
constexpr uint32_t OPTION_KEY2 = 0x4C5D6E7F;

constexpr uint32_t kOpen = 0xAA;       // level 0
constexpr uint32_t kPermanent = 0xCC;  // level 2: must never be written
// Any value but the two above means level 1. It is a constant on purpose, so that no mistake in a
// calculation can ever write level 2.
constexpr uint32_t kLevel1 = 0x55;
constexpr uint16_t kLockedOptionByte = 0xFF00;  // level 1 as an option byte with its complement
static_assert(kLevel1 != kOpen && kLevel1 != kPermanent, "this must be level 1");

constexpr std::chrono::seconds kEraseTimeout{60};  // removing the protection erases the whole flash

// Registers of Nordic's control access port.
constexpr uint8_t kNordicReset = 0x00;
constexpr uint8_t kNordicEraseAll = 0x04;
constexpr uint8_t kNordicEraseAllStatus = 0x08;
constexpr uint8_t kNordicProtectStatus = 0x0C;

void waitForPort(DebugProbe& probe, uint8_t port, uint8_t address, uint32_t value) {
    const auto end = std::chrono::steady_clock::now() + kEraseTimeout;
    while (probe.readAp(port, address) != value) {
        if (std::chrono::steady_clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the chip did not finish erasing");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

int levelOf(uint32_t rdp) {
    return rdp == kOpen ? 0 : rdp == kPermanent ? 2 : 1;
}

void waitWhile(DebugProbe& probe, uint32_t address, uint32_t busyBits) {
    const auto end = std::chrono::steady_clock::now() + kEraseTimeout;
    for (;;) {
        try {
            if ((probe.readWord(address) & busyBits) == 0) return;
        } catch (const ProbeError& error) {
            // Some chips let the debugger wait while they erase.
            if (error.kind() != ProbeError::Kind::Wait) throw;
        }
        if (std::chrono::steady_clock::now() > end) {
            throw ProbeError(ProbeError::Kind::Timeout, "the flash controller of the chip did not finish within 60 seconds");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void writeKeys(DebugProbe& probe, uint32_t address, uint32_t first, uint32_t second) {
    probe.writeWord(address, first);
    probe.writeWord(address, second);
}

[[noreturn]] void staysLocked(const char* bit) {
    throw ProbeError(ProbeError::Kind::Flash, std::string("the chip does not let its option bytes be changed (") + bit + ")");
}

void refuseLevel2(int level) {
    if (level == 2) {
        throw ProbeError(ProbeError::Kind::Protected, "protection level 2 is permanent: this chip cannot be changed any more");
    }
}

}  // namespace

std::optional<ReadProtection> ReadProtection::forChip(const std::string& chipName) {
    std::string name = chipName;
    for (char& c : name) {
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    }
    const auto is = [&](std::initializer_list<const char*> prefixes) {
        for (const char* p : prefixes) {
            if (name.rfind(p, 0) == 0) return true;
        }
        return false;
    };
    ReadProtection r;
    const auto optionBytes = [&](uint8_t key) {
        r.m_kind = Kind::OptionBytes;
        r.m_base = 0x40022000;
        r.m_optionBytes = 0x1FFFF800;
        r.m_halfwords = 8;
        r.m_openKey = key;
        return r;
    };
    const auto artery = [&](uint32_t base, uint32_t userData, uint32_t halfwords) {
        optionBytes(0xA5);
        r.m_base = base;
        r.m_optionBytes = userData;
        r.m_halfwords = halfwords;
        r.m_artery = true;
        return r;
    };
    const auto simple = [&](Kind kind, uint32_t base) {
        r.m_kind = kind;
        r.m_base = base;
        return r;
    };

    if (is({"STM32F0", "STM32F3", "APM32F0", "HK32F0"})) {
        optionBytes(0xAA);
        r.m_showsLevel2 = is({"STM32F0", "STM32F3"});  // on STM32F1 the same bit is a user option
        return r;
    }
    if (is({"STM32F1", "GD32F1", "GD32F3", "GD32E1", "GD32E2", "APM32F1", "AIR32F1", "CH32F1"})) return optionBytes(0xA5);
    if (is({"AT32F403", "AT32F407", "AT32A403", "AT32F413"})) return artery(0x40022000, 0x1FFFF800, 24);
    if (is({"AT32F415", "AT32F421", "AT32F425"})) return artery(0x40022000, 0x1FFFF800, 8);
    if (is({"AT32F423", "AT32F402", "AT32F405"})) return artery(0x40023C00, 0x1FFFF800, 8);
    if (is({"AT32F435", "AT32F437"})) return artery(0x40023C00, 0x1FFFC000, 34);
    if (is({"STM32F2", "STM32F4", "STM32F7", "GD32F4", "APM32F4"})) return simple(Kind::OptionControl, 0x40023C00);
    if (is({"STM32L4", "STM32G0", "STM32G4", "STM32C0"})) return simple(Kind::OptionRegister, 0x40022000);
    if (is({"PY32F002A", "PY32F003", "PY32F030", "PY32F031"})) return simple(Kind::OptionRegister, 0x40022000);
    if (is({"STM32WB5", "STM32WB3", "STM32WB1", "STM32WL"})) return simple(Kind::OptionRegister, 0x58004000);
    if (is({"STM32L5"})) {
        simple(Kind::OptionRegister, 0x40022000);
        r.m_trustZone = true;
        return r;
    }
    if (is({"STM32H7"}) && !is({"STM32H7R", "STM32H7S"})) return simple(Kind::OptionStart, 0x52002000);
    if (is({"NRF52", "NRF53", "NRF91"})) {
        r.m_kind = Kind::Nordic;
        if (is({"NRF52"})) r.m_controlPorts = {1};
        else if (is({"NRF53"})) r.m_controlPorts = {3, 2};  // the network core first
        else r.m_controlPorts = {4};
        r.m_corePortTells = is({"NRF53"});
        return r;
    }
    if (is({"NRF54L"})) {
        r.m_kind = Kind::NordicL;
        r.m_controlPorts = {2};
        r.m_corePortTells = true;
        return r;
    }
    if (is({"ATSAMD1", "ATSAMD2", "ATSAMDA", "ATSAMD5", "ATSAME5", "PIC32CX"})) return simple(Kind::Microchip, 0x41002100);
    if (is({"STM32L0"})) return simple(Kind::Eeprom, 0x40022000);
    if (is({"STM32L1"})) return simple(Kind::Eeprom, 0x40023C00);
    return std::nullopt;
}

int ReadProtection::level(DebugProbe& probe) const {
    switch (m_kind) {
    case Kind::OptionBytes: {
        const uint32_t status = probe.readWord(m_base + 0x1C);  // FLASH_OBR, or FLASH_USD
        if ((status & (1u << 1)) == 0) return 0;
        return m_showsLevel2 && (status & (1u << 2)) != 0 ? 2 : 1;
    }
    case Kind::OptionControl: return levelOf((probe.readWord(m_base + 0x14) >> 8) & 0xFF);
    case Kind::OptionRegister: return levelOf(probe.readWord(m_base + (m_trustZone ? 0x40 : 0x20)) & 0xFF);
    case Kind::OptionStart: return levelOf((probe.readWord(m_base + 0x1C) >> 8) & 0xFF);
    case Kind::Eeprom: return levelOf(probe.readWord(m_base + 0x1C) & 0xFF);
    case Kind::Nordic:
    case Kind::NordicL:
        // CSW.DeviceEn of the main core. The second core of the nRF5340 is often switched off, which
        // looks the same as locked, so it is not asked.
        if (m_corePortTells) return (probe.readAp(0, 0x00) & (1u << 6)) != 0 ? 0 : 1;
        return probe.readAp(m_controlPorts.front(), kNordicProtectStatus) != 0 ? 0 : 1;
    case Kind::Microchip: return (probe.readWord(m_base) & (1u << 16)) != 0 ? 1 : 0;  // STATUSB.PROT
    }
    return 0;
}

bool ReadProtection::lock(DebugProbe& probe) const {
    // Already done, but the chip was not switched off since. An erased option byte, which locks an
    // Artery chip, proves too little here: another chip than the selected one may look the same.
    if (!m_artery && hasLockedOptionByte(probe)) return false;
    return change(probe, true);
}

// The STM32F0 and F3 load their option bytes only at the next power-on. Until then the register
// shows the old state, and only the option byte itself tells. Nothing but the value that lock()
// writes counts.
bool ReadProtection::hasLockedOptionByte(DebugProbe& probe) const {
    if (m_kind != Kind::OptionBytes) return false;
    return (probe.readWord(m_optionBytes) & 0xFFFF) == (m_artery ? 0xFFFFu : kLockedOptionByte);
}

bool ReadProtection::isLocked(DebugProbe& probe) const {
    return level(probe) >= 1 || hasLockedOptionByte(probe);
}

bool ReadProtection::unlock(DebugProbe& probe) const { return change(probe, false); }

bool ReadProtection::change(DebugProbe& probe, bool wantLock) const {
    const int now = level(probe);
    if (wantLock && now >= 1) return false;
    refuseLevel2(now);
    switch (m_kind) {
    case Kind::OptionBytes: return now != (wantLock ? 1 : 0) && changeOptionBytes(probe, wantLock);
    case Kind::OptionControl: return now != (wantLock ? 1 : 0) && changeOptionControl(probe, wantLock);
    case Kind::OptionRegister: return changeOptionRegister(probe, wantLock);  // also looks at TrustZone
    case Kind::OptionStart: return now != (wantLock ? 1 : 0) && changeOptionStart(probe, wantLock);
    case Kind::Eeprom: return now != (wantLock ? 1 : 0) && changeEeprom(probe, wantLock);
    case Kind::Nordic:
    case Kind::NordicL:
    case Kind::Microchip:
        if (wantLock) throw ProbeError(ProbeError::Kind::Unsupported, "locking this chip is not supported");
        if (now == 0) return false;
        if (m_kind == Kind::Nordic) eraseNordic(probe);
        else if (m_kind == Kind::NordicL) eraseNordicL(probe);
        else eraseMicrochip(probe);
        return true;
    }
    return false;
}

// Nordic's control access port erases everything and opens the chip (nRF product specifications,
// "CTRL-AP"). Newer chips lock themselves again at the next power-on unless their program forbids it.
void ReadProtection::eraseNordic(DebugProbe& probe) const {
    for (uint8_t port : m_controlPorts) {
        probe.writeAp(port, kNordicEraseAll, 1);
        waitForPort(probe, port, kNordicEraseAllStatus, 0);
        probe.writeAp(port, kNordicReset, 1);
        probe.writeAp(port, kNordicReset, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (level(probe) != 0) throw ProbeError(ProbeError::Kind::Flash, "the chip was erased but is still locked; disconnect its power and try again");
}

void ReadProtection::eraseNordicL(DebugProbe& probe) const {
    constexpr uint32_t kReady = 1, kBusy = 2;       // ERASEALLSTATUS
    constexpr uint32_t kHardReset = 2, kPinReset = 4;  // RESET
    const uint8_t port = m_controlPorts.front();
    for (int attempt = 0; attempt < 3; ++attempt) {
        probe.writeAp(port, kNordicEraseAll, 1);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        uint32_t status = kBusy;
        while ((status = probe.readAp(port, kNordicEraseAllStatus)) == kBusy) {
            if (std::chrono::steady_clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the chip did not finish erasing");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        probe.writeAp(port, kNordicReset, status == kReady ? kHardReset : kPinReset);
        probe.writeAp(port, kNordicReset, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (status == kReady) return;
    }
    throw ProbeError(ProbeError::Kind::Flash, "the chip could not be erased");
}

// Chip erase through the address of the device service unit that stays open on a locked chip.
void ReadProtection::eraseMicrochip(DebugProbe& probe) const {
    constexpr uint32_t kChipErase = 1u << 4;
    constexpr uint32_t kDone = 1u << 8, kFail = 1u << 11;  // STATUSA is the second byte
    constexpr uint32_t kEraseLocked = 1u << 21;            // STATUSB.CELCK
    if (probe.readWord(m_base) & kEraseLocked) {
        throw ProbeError(ProbeError::Kind::Protected, "the program on this chip has forbidden erasing it from outside");
    }
    probe.writeWord(m_base, kChipErase | kDone | kFail);  // old results are cleared by writing 1
    const auto end = std::chrono::steady_clock::now() + kEraseTimeout;
    for (;;) {
        const uint32_t status = probe.readWord(m_base);
        if (status & kFail) throw ProbeError(ProbeError::Kind::Flash, "the chip reports that the erase failed");
        if (status & kDone) break;
        if (std::chrono::steady_clock::now() > end) throw ProbeError(ProbeError::Kind::Timeout, "the chip did not finish erasing");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // The chip looks at its protection only after a reset.
    probe.setReset(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    probe.setReset(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

// The option bytes can only be erased together. An erased block means level 1, so removing the
// protection has to write the "open" key right afterwards; the chip then erases its flash.
// Locking keeps the flash, and every other option byte is written back as it was.
bool ReadProtection::changeOptionBytes(DebugProbe& probe, bool wantLock) const {
    const uint32_t keys = m_base + 0x04;
    const uint32_t optionKeys = m_base + 0x08;
    const uint32_t status = m_base + 0x0C;
    const uint32_t control = m_base + 0x10;
    constexpr uint32_t BUSY = 1u << 0;
    constexpr uint32_t PROGRAM = 1u << 4;
    constexpr uint32_t ERASE = 1u << 5;
    constexpr uint32_t START = 1u << 6;
    constexpr uint32_t UNLOCKED = 1u << 9;

    std::vector<uint16_t> block;
    if (wantLock) {
        std::vector<uint32_t> words(m_halfwords / 2);
        probe.readMemory(m_optionBytes, words.data(), words.size());
        for (uint32_t word : words) {
            block.push_back(uint16_t(word));
            block.push_back(uint16_t(word >> 16));
        }
        if (!m_artery && (block[0] & 0xFF) != m_openKey) {
            throw ProbeError(ProbeError::Kind::Flash, "the option bytes do not look as expected; nothing was changed");
        }
    }

    writeKeys(probe, keys, KEY1, KEY2);
    writeKeys(probe, optionKeys, KEY1, KEY2);
    const uint32_t old = probe.readWord(control);
    if ((old & UNLOCKED) == 0) staysLocked("OPTWRE");

    waitWhile(probe, status, BUSY);
    probe.writeWord(control, old | ERASE);
    probe.writeWord(control, old | ERASE | START);
    waitWhile(probe, status, BUSY);
    probe.writeWord(control, old & ~ERASE);

    probe.writeWord(control, old | PROGRAM);
    if (wantLock) {
        // STM32: 0x00 is level 1 on every family here. Artery: an erased value means "protected".
        block[0] = m_artery ? 0xFFFF : kLockedOptionByte;
        for (size_t i = 0; i < block.size(); ++i) {
            if (block[i] == 0xFFFF) continue;  // what an erased halfword holds anyway
            probe.writeHalfword(m_optionBytes + uint32_t(2 * i), block[i]);
            waitWhile(probe, status, BUSY);
        }
    } else {
        // The upper byte is the complement; Artery chips add it themselves.
        const uint16_t key = m_artery ? m_openKey : uint16_t(m_openKey | (0xFF & ~m_openKey) << 8);
        probe.writeHalfword(m_optionBytes, key);
        waitWhile(probe, status, BUSY);
    }
    probe.writeWord(control, old & ~PROGRAM);
    return true;
}

bool ReadProtection::changeOptionControl(DebugProbe& probe, bool wantLock) const {
    const uint32_t status = m_base + 0x0C;
    const uint32_t control = m_base + 0x14;
    constexpr uint32_t BUSY = 1u << 16;
    constexpr uint32_t LOCKED = 1u << 0;
    constexpr uint32_t START = 1u << 1;
    constexpr uint32_t RDP = 0xFFu << 8;

    writeKeys(probe, m_base + 0x04, KEY1, KEY2);
    writeKeys(probe, m_base + 0x08, OPTION_KEY1, OPTION_KEY2);
    const uint32_t old = probe.readWord(control);
    if (old & LOCKED) staysLocked("OPTLOCK");

    waitWhile(probe, status, BUSY);
    probe.writeWord(control, (old & ~RDP) | (wantLock ? kLevel1 : kOpen) << 8 | START);
    waitWhile(probe, status, BUSY);
    return true;
}

bool ReadProtection::changeOptionRegister(DebugProbe& probe, bool wantLock) const {
    const uint32_t optionKeys = m_base + (m_trustZone ? 0x10 : 0x0C);
    const uint32_t status = m_base + (m_trustZone ? 0x20 : 0x10);
    const uint32_t control = m_base + (m_trustZone ? 0x28 : 0x14);
    const uint32_t options = m_base + (m_trustZone ? 0x40 : 0x20);
    constexpr uint32_t BUSY = 1u << 16;
    constexpr uint32_t START = 1u << 17;
    constexpr uint32_t OPTIONS_LOCKED = 1u << 30;
    constexpr uint32_t FLASH_LOCKED = 1u << 31;
    constexpr uint32_t TZEN = 1u << 31;  // of the options: TrustZone is on

    const uint32_t old = probe.readWord(options);
    const bool trustZoneOn = m_trustZone && (old & TZEN) != 0;
    if (wantLock && trustZoneOn) {
        throw ProbeError(ProbeError::Kind::Unsupported, "locking a chip with TrustZone switched on is not supported yet");
    }
    if (levelOf(old & 0xFF) == (wantLock ? 1 : 0) && !trustZoneOn) return false;

    writeKeys(probe, m_base + 0x08, KEY1, KEY2);
    writeKeys(probe, optionKeys, OPTION_KEY1, OPTION_KEY2);
    const uint32_t oldControl = probe.readWord(control);
    if (oldControl & OPTIONS_LOCKED) staysLocked("OPTLOCK");

    waitWhile(probe, status, BUSY);
    uint32_t value = (old & ~0xFFu) | (wantLock ? kLevel1 : kOpen);
    // TrustZone can only be switched off together with the protection.
    if (trustZoneOn) value &= ~TZEN;
    probe.writeWord(options, value);
    probe.writeWord(control, oldControl | START);
    waitWhile(probe, status, BUSY);
    probe.writeWord(control, FLASH_LOCKED | OPTIONS_LOCKED);
    return true;
}

bool ReadProtection::changeOptionStart(DebugProbe& probe, bool wantLock) const {
    const uint32_t control = m_base + 0x18;
    const uint32_t current = m_base + 0x1C;
    const uint32_t wanted = m_base + 0x20;
    const uint32_t clearErrors = m_base + 0x24;
    constexpr uint32_t LOCKED = 1u << 0;
    constexpr uint32_t START = 1u << 1;
    constexpr uint32_t BUSY = 1u << 0;
    constexpr uint32_t CHANGE_ERROR = 1u << 30;
    constexpr uint32_t RDP = 0xFFu << 8;

    if (probe.readWord(control) & LOCKED) {
        writeKeys(probe, m_base + 0x08, OPTION_KEY1, OPTION_KEY2);
        if (probe.readWord(control) & LOCKED) staysLocked("OPTLOCK");
    }
    probe.writeWord(wanted, (probe.readWord(wanted) & ~RDP) | (wantLock ? kLevel1 : kOpen) << 8);
    probe.writeWord(clearErrors, CHANGE_ERROR);
    probe.writeWord(control, START);
    waitWhile(probe, current, BUSY);
    const bool failed = (probe.readWord(current) & CHANGE_ERROR) != 0;
    probe.writeWord(control, LOCKED);
    if (failed) throw ProbeError(ProbeError::Kind::Flash, "the chip refused the change of its option bytes (OPTCHANGEERR)");
    return true;
}

bool ReadProtection::changeEeprom(DebugProbe& probe, bool wantLock) const {
    const uint32_t control = m_base + 0x04;
    constexpr uint32_t OPTION_BYTES = 0x1FF80000;
    constexpr uint32_t LOCKED = 1u << 0;
    constexpr uint32_t OPTIONS_LOCKED = 1u << 2;
    constexpr uint32_t BUSY = 1u << 0;

    if (probe.readWord(control) & LOCKED) writeKeys(probe, m_base + 0x0C, 0x89ABCDEF, 0x02030405);
    writeKeys(probe, m_base + 0x14, 0xFBEAD9C8, 0x24252627);
    if (probe.readWord(control) & OPTIONS_LOCKED) staysLocked("OPTLOCK");

    // The upper half is the complement of the lower one. Level 1 is written as 0x00.
    probe.writeWord(OPTION_BYTES, wantLock ? 0xFFFF0000 : 0xFF5500AA);
    waitWhile(probe, m_base + 0x18, BUSY);
    return true;
}

}  // namespace native
