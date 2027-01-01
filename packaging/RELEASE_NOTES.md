## What is new in 1.1.3

### New
- **Lock after programming.** The Program button has a menu with its options. With this one on, a single click writes, verifies and
  locks the chip; the button then shows a small lock. Profiles keep the choice.
- The chip is asked afterwards whether it is locked, also after the Lock button. If it does not say so, the run fails.

### Changed
- The program options moved from the settings panel into the menu of the Program button, *Connect under reset* into the Connection
  box. The window needs less height.

### Fixed
- With several probes plugged in, ColdHex selects the one used last again when it starts, and not the first in the list.
- Programming a locked chip stops at once and says why. Before, the speed was lowered step by step and stayed low.

### Good to know
- Many chips, such as the STM32F7, run their program only after the power was off for a moment once they have been locked.
