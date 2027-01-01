## What is new in 1.1.1

**ColdHex stands on its own feet.** The probe-rs program and the helper written in Rust are gone. ColdHex now does everything
itself, in C++: smaller packages, no other program in the background, and the same behaviour on Windows and Linux.

### New
- ColdHex connects by itself to many more families: STM32H7, H5, U5, U3, L5, WBA, C5 and G5, Nordic nRF51 to nRF91, Silicon Labs
  EFM32 and EFR32, Microchip SAM D/E, Infineon XMC4, TLE98 and PSOC, TI MSPM0, NXP LPC55S, MCX and i.MX RT, RP2040 and RP2350.
- Unlock for nRF52, nRF53, nRF54L, nRF91 and SAM D/E without another program.
- A clear message when a probe was unplugged.

### Removed
- **JTAG.** ColdHex uses SWD only. TI CC13xx and CC26xx, which have only JTAG, are no longer in the list.
- STM32N6, NXP S32K3, TI CC23xx and CC27xx.
- J-Link probes without SEGGER's J-Link software.
- Unlock for EFM32 and EFR32.

### Good to know
- On real boards this version was tried with STM32F407 and Puya PY32E407. The new families follow the documentation of the chip
  makers and have only been tested with simulated chips. Reports, good or bad, are welcome in the issue tracker.
- RP2040, RP2350, PSOC Control C3 and PSOC Edge need a CMSIS-DAP probe; an ST-Link cannot reach them.
- J-Link probes have not been tried with this version.
