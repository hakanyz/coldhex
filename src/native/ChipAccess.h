#pragma once

#include "DebugProbe.h"

#include <optional>
#include <string>
#include <vector>

namespace native {

// What has to be known about a chip to reach its memory and its core. Most chips need nothing.
struct ChipAccess {
    MemoryPort port;  // leads to the core and the memory

    // Bits that keep the debug connection alive while the chip sleeps. They are set after every
    // connection and cleared at its end. Some lie behind another port than the core.
    struct Bits {
        uint8_t port;
        uint32_t address;
        uint32_t mask;
    };
    std::vector<Bits> keepAwake;

    // Most chips can be connected to while the reset pin is held low. The others have to run: the
    // chip is then restarted through the debug port, after a short pulse on the pin if that helps.
    enum class ResetPin { Hold, Pulse, Ignore };
    ResetPin resetPin = ResetPin::Hold;

    // Where the program begins when the usual way to stop a chip after a reset stops in its boot
    // program instead. The address of the vector table; a breakpoint is then set on the first
    // instruction of the program.
    std::optional<uint32_t> stopAtProgramOf;

    // Registers to change: the bits of `clear` become 0, then those of `set` become 1.
    struct Change {
        uint32_t address;
        uint32_t clear;
        uint32_t set;
    };
    std::vector<Change> afterConnect;   // once the chip can be reached
    std::vector<Change> beforeRestart;  // each time before it is restarted through the debug port

    // After a restart the boot program keeps the debugger out for a moment. This register reads as 0
    // until it is done.
    std::optional<uint32_t> readyWhenNotZero;

    // `core` is the type of the main core, for example "armv7em"; `accessPort` its debug port.
    static ChipAccess forChip(const std::string& chipName, const std::string& core, uint8_t accessPort);
};

}  // namespace native
