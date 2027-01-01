#include "ChipAccess.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>

namespace native {

// The addresses are those of the DBGMCU unit in ST's reference manuals (RM0433, RM0477, RM0456), of
// Microchip's DSU and of Infineon's SCU;
// what Silicon Labs and Nordic chips need is known from probe-rs. Checked against probe-rs, which is under the MIT or Apache-2.0 licence.
ChipAccess ChipAccess::forChip(const std::string& chipName, const std::string& core, uint8_t accessPort) {
    ChipAccess access;
    access.port.number = accessPort;
    access.port.trustZone = core == "armv8m";

    std::string name = chipName;
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    const auto is = [&](std::initializer_list<const char*> families) {
        return std::any_of(families.begin(), families.end(), [&](const char* f) { return name.rfind(f, 0) == 0; });
    };

    if (is({"STM32H7"})) {
        // Sleep, stop and standby of both domains, and the debug clocks of D1 and D3. Port 2 works
        // even while the domain of the core is off; the H7R and H7S have no such port.
        constexpr uint32_t kDebugInAllModes = 0x3F;
        constexpr uint32_t kDebugClocks = 1u << 21 | 1u << 22;
        const uint8_t port = is({"STM32H7R", "STM32H7S"}) ? 1 : 2;
        access.keepAwake.push_back({port, 0xE00E1004, kDebugInAllModes | kDebugClocks});
    } else if (is({"STM32H5", "STM32L5", "STM32U3", "STM32U5", "STM32WBA"})) {
        access.keepAwake.push_back({accessPort, 0xE0044004, 0x06});  // stop and standby
    } else if (is({"ATSAMD1", "ATSAMD2", "ATSAMDA", "ATSAMD5", "ATSAME5", "PIC32CX"})) {
        // The device service unit holds the core in reset when SWCLK was low at the end of a reset.
        // Writing 1 to CRSTEXT lets it go; the other bytes of the word do nothing when they are 0.
        access.resetPin = ChipAccess::ResetPin::Pulse;
        access.afterConnect.push_back({0x41002100, 0xFFFFFFFF, 0x00000200});
    } else if (is({"XMC4"})) {
        access.resetPin = ChipAccess::ResetPin::Pulse;
        access.stopAtProgramOf = 0x0C000000;
        access.beforeRestart.push_back({0x50004010, 0x00000F00, 0});  // STCON.SWCON: start from flash
        access.beforeRestart.push_back({0x50004408, 0xFFFFFFFF, 1});  // RSTCLR: forget the last reset, or it starts as after power-on
        access.readyWhenNotZero = 0x50004000;                         // the ID of the system control unit
    } else if (is({"LPC802", "LPC804"})) {
        access.resetPin = ChipAccess::ResetPin::Pulse;
        access.stopAtProgramOf = 0;
        access.beforeRestart.push_back({0x40048000, 0xFFFFFFFF, 2});  // SYSMEMREMAP: the vectors of the flash, not of the boot program
    } else if (is({"NRF51", "NRF52", "NRF53", "NRF54L", "NRF91"})) {
        access.resetPin = ChipAccess::ResetPin::Ignore;  // it is an ordinary pin unless the program says otherwise
    } else if (is({"EFM32PG1", "EFM32JG1", "EFR32BG1", "EFR32FG1", "EFR32MG1", "EFR32ZG1"})) {
        access.resetPin = ChipAccess::ResetPin::Pulse;
        access.stopAtProgramOf = 0;
    } else if (is({"EFM32PG2", "EFR32BG2", "EFR32FG2", "EFR32MG2", "EFR32ZG2"})) {
        access.resetPin = ChipAccess::ResetPin::Pulse;
        access.stopAtProgramOf = is({"EFR32FG23", "EFR32MG24", "EFR32MG26", "EFM32PG26"}) ? 0x08000000 : 0;
    }
    return access;
}

}  // namespace native
