# Chip data for ColdHex's own engine

These `*.yaml` files are built into the ColdHex executable. They describe the memory of each chip
and contain the flash algorithms of the chip makers, taken from their CMSIS-Packs.

They come unchanged from the `probe-rs/targets` folder of probe-rs
(https://github.com/probe-rs/probe-rs, state of 2026-12-30), Copyright (c) 2019 probe-rs, used
under the MIT licence (`LICENSE-MIT`) or the Apache-2.0 licence (`LICENSE-APACHE`). Families without
a Cortex-M core are left out, because the engine cannot use them.

To update them, replace the files and run CMake again; `tst_chipdatabase` checks every file.
