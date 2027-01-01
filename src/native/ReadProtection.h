#pragma once

#include "ArmTarget.h"

#include <optional>
#include <string>
#include <vector>

namespace native {

// Read-out protection ("RDP"; Artery calls it FAP): keeps the flash from being read through the
// debug port. ColdHex sets and removes level 1 only. Level 2 is permanent and never written.
//
// Every chip family has its own registers for this. The recipes follow the reference manuals, the
// vendors' libraries and OpenOCD; docs/PROTECTION.md lists the sources.
class ReadProtection {
public:
    // Empty when there is no known way for this chip.
    static std::optional<ReadProtection> forChip(const std::string& chipName);

    // True when a locked chip does not even let the debugger reach its core. level() and unlock()
    // then need nothing but an attached probe.
    bool worksWithoutCore() const { return m_kind == Kind::Nordic || m_kind == Kind::NordicL || m_kind == Kind::Microchip; }
    bool canLock() const { return !worksWithoutCore(); }

    // 0 = off, 1, or 2 (permanent).
    int level(DebugProbe& probe) const;

    // Both return false when the chip is already in the wanted state; nothing is written then. The
    // chip has to be halted. A new level counts after the next power-on at the latest.
    //
    // Sets level 1. The flash keeps its content.
    bool lock(DebugProbe& probe) const;
    // Whether the chip is locked, or will be from the next power-on. To check the work of lock().
    bool isLocked(DebugProbe& probe) const;
    // Removes level 1. The chip erases its whole flash. Throws for a chip with level 2.
    bool unlock(DebugProbe& probe) const;

private:
    enum class Kind {
        OptionBytes,     // a block of option bytes in flash (STM32F0/F1/F3 and clones, Artery AT32)
        OptionControl,   // a byte in FLASH_OPTCR (STM32F2/F4/F7 and clones)
        OptionRegister,  // the low byte of FLASH_OPTR (STM32L4, L5, G0, G4, C0, WB, WL, PY32F0)
        OptionStart,     // a byte in FLASH_OPTSR (STM32H7)
        Eeprom,          // a word in the option bytes of STM32L0 and L1
        Nordic,          // the control access port of nRF52, nRF53 and nRF91
        NordicL,         // that of nRF54L
        Microchip        // the device service unit of SAM D, SAM E and PIC32CX
    };

    bool changeOptionBytes(DebugProbe& probe, bool wantLock) const;
    bool changeOptionControl(DebugProbe& probe, bool wantLock) const;
    bool changeOptionRegister(DebugProbe& probe, bool wantLock) const;
    bool changeOptionStart(DebugProbe& probe, bool wantLock) const;
    bool changeEeprom(DebugProbe& probe, bool wantLock) const;
    bool change(DebugProbe& probe, bool wantLock) const;
    bool hasLockedOptionByte(DebugProbe& probe) const;
    void eraseNordic(DebugProbe& probe) const;
    void eraseNordicL(DebugProbe& probe) const;
    void eraseMicrochip(DebugProbe& probe) const;

    Kind m_kind = Kind::OptionControl;
    uint32_t m_base = 0;  // of the flash controller

    // For OptionBytes only.
    uint32_t m_optionBytes = 0;    // where the block lies
    uint32_t m_halfwords = 0;      // and how long it is
    uint8_t m_openKey = 0;         // the value that means "not protected"
    bool m_artery = false;
    bool m_showsLevel2 = false;    // the status register tells level 2 apart

    bool m_trustZone = false;      // for OptionRegister: the layout of STM32L5
    std::vector<uint8_t> m_controlPorts;  // for Nordic: one for each core
    bool m_corePortTells = false;         // for Nordic: the port of the core shows the state, not the control port
};

}  // namespace native
