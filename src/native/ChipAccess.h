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

    // Registers of an access port itself, for chips that have to be woken or opened before their
    // memory can be reached. Written right after the connection, and at its end.
    struct PortWrite {
        uint8_t port;
        uint8_t address;
        uint32_t value;
    };
    std::vector<PortWrite> openPorts;
    std::vector<PortWrite> closePorts;

    // Several chips or cores on one SWD wire: the number that calls this one.
    uint32_t targetSelect = 0;
    // The chip lets a debugger in only when SWDIO and SWCLK are high while it starts.
    bool openWithLinesHigh = false;
    // A register of another port that restarts the chip, instead of the usual request.
    struct Restart {
        MemoryPort port;
        uint32_t address;
        uint32_t value;
    };
    std::optional<Restart> restart;

    // NXP: after a reset the boot program closes the way to the core until a debugger asks for it
    // at this port, the "debug mailbox".
    std::optional<uint8_t> mailboxPort;

    // The boot program does not let the chip be stopped at a certain place after a restart. It is
    // stopped wherever it is after this many milliseconds, which is enough for working with the flash.
    std::optional<int> bootMilliseconds;

    // TI MSPM0: a chip that was empty at power-on goes back to its boot program at every restart,
    // also when it has a program by now.
    bool mayStayInBootProgram = false;

    // After a restart the boot program keeps the debugger out for a moment. This register reads as 0
    // until it is done.
    std::optional<uint32_t> readyWhenNotZero;

    // `core` is the type of the main core, for example "armv7em"; `accessPort` the number of its
    // debug port, or `portAddress` its address on chips with the newer kind (ADIv6).
    static ChipAccess forChip(const std::string& chipName, const std::string& core, uint8_t accessPort, uint32_t portAddress = 0);
};

}  // namespace native
