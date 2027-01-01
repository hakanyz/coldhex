## What is new in 1.1.2

### New
- **Lock and Unlock with a J-Link.** The same recipes as with ST-Link and CMSIS-DAP probes, and the protection is shown after
  connecting.

### Fixed
- **A J-Link no longer opens a locked chip by itself.** SEGGER's software removes the read-out protection while it connects to some
  chips, and that erases the flash. ColdHex now looks at the protection first and refuses to erase or program a locked chip until
  you press Unlock.
- Before erasing or programming with a J-Link, ColdHex checks that the wires are good, and says so when they are not.

### Good to know
- On real boards this version was tried with an STM32F407 and a J-Link, and with an STM32F746 (the first Cortex-M7) and an ST-Link.
  The version before it was tried with an STM32F407 and an ST-Link and a CMSIS-DAP probe. Lock and Unlock with a J-Link have not
  been tried with other chip families yet.
- Not possible with a J-Link: unlocking Nordic and Microchip SAM chips, and *connect under reset*.

New since 1.1.0: ColdHex no longer needs probe-rs, and JTAG is gone. See the
[notes of 1.1.1](https://github.com/hakanyz/coldhex/releases/tag/v1.1.1).
