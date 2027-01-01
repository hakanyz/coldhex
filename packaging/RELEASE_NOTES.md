## What is new in 1.1.0

**ColdHex has its own engine.** On Windows and Linux it now talks to ST-Link and CMSIS-DAP probes directly. It was tested on
STM32F407, APM32F407 (Geehy) and GD32F470 boards. Chips and connections it does not support yet, such as STM32H7, nRF,
RP2040 and JTAG, still use probe-rs; ColdHex picks the right one by itself.

### Fixed
- **Connect under reset** failed on many chips. It now works with the own engine.
- **Erase and Read used the wrong memory** on chips whose data also lists external flash, for example STM32H7 and STM32F7.
  Erase could report success although nothing had been erased.
- Linux: the USB rules now cover all CMSIS-DAP probes that carry this name, not only one DAPLink model.

### New
- Older CMSIS-DAP probes (v1) work with the own engine too.
- Lock, Unlock and the protection status in the own engine.
- Linux: a ColdHex installed from the `.deb` package now updates itself, as on Windows. The step to 1.1.0 itself still has to
  be made by hand: download the `.deb` and run `sudo apt install ./coldhex_1.1.0_amd64.deb`.

### Good to know
- The own engine has been tried on real Cortex-M4 chips only. If it does not work with your chip, switch it off under
  **Tools > Use ColdHex's Own Engine** and please open an issue.
- Not tried with this version: J-Link probes and Artery AT32 chips.
- The own engine and the self-update have not been tried on a real Linux computer with a board yet. Reports are welcome.
