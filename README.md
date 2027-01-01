# ColdHex

[![Build and package](https://github.com/hakanyz/coldhex/actions/workflows/build.yml/badge.svg)](https://github.com/hakanyz/coldhex/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/hakanyz/coldhex)](https://github.com/hakanyz/coldhex/releases/latest)
[![License: LGPL v3](https://img.shields.io/badge/license-LGPL--3.0-blue.svg)](LICENSE)

A desktop flash programmer for ARM Cortex-M microcontrollers. ColdHex works with **ST-Link**,
**J-Link** and **CMSIS-DAP** probes and with the chips of many makers – STM32, GD32, Geehy APM32,
Artery AT32, NXP, Nordic, TI and more – in one window.

![ColdHex: switching profiles, the memory view and the Updated note](docs/demo.gif)

**[Download](https://github.com/hakanyz/coldhex/releases/latest)** ·
[Quick start](#quick-start) · [Probe drivers](#probe-drivers) · [Building from source](#building-from-source)

## Features

**Programming**

- Connect, erase, program, verify, read back and reset, with progress in the status bar and a Stop button
- Intel HEX, raw binary and ELF files, also by drag and drop
- Two firmware files in one run, for example a bootloader and an application. Overlaps and writes
  outside the chip's flash are refused.
- Files that are rebuilt on disk are reloaded and marked *Updated* until they have been programmed
- Lock and Unlock for read-out protection level 1. The permanent level 2 is never written.
- For production: *Lock after programming*, in the menu of the Program button, writes, verifies and locks a board with one click

**Working with many boards**

- More than 4,000 chips, searchable by any part of the name
- Profiles keep the chip, connection, options and files of a board; they can be exported and imported
- SWD with adjustable speed, *connect under reset*, and an automatic retry at a lower speed

**When something goes wrong**

- Failed connections are explained in plain words: wiring, power, USB driver, a probe in use, a locked chip
- *System Check* finds missing drivers and tools and says how to fix them
- A wiring guide, and a console that logs every step

## Tested hardware

The logic is covered by automated tests. On real boards, ColdHex was tried with ST-Link, J-Link and
CMSIS-DAP probes:

| | STM32F407 | STM32F746 | APM32F407 | GD32F470 |
|---|---|---|---|---|
| Connect, read, erase, program, verify | yes | yes, with an ST-Link | yes | yes, with an ST-Link |
| Lock and Unlock (level 1) | yes | yes, with an ST-Link | yes, with an ST-Link | yes, with an ST-Link |

Other chip families use the data of the chip makers but have not been tried by the project yet. Reports, good or bad, are welcome in the
[issue tracker](https://github.com/hakanyz/coldhex/issues).

## Install

Download the file for your system from the [latest release](https://github.com/hakanyz/coldhex/releases/latest).

| System (64-bit) | File | How |
|---|---|---|
| Windows 10/11 | `coldhex-<version>-win64.exe` | Run the installer. It needs no administrator rights. |
| Windows 10/11, portable | `coldhex-<version>-win64.zip` | Unpack and start `bin\coldhex.exe` |
| Ubuntu 22.04 | `coldhex_<version>_amd64.deb` | `sudo apt install ./coldhex_<version>_amd64.deb` |
| Other Linux | `coldhex-<version>-Linux.tar.gz` | Unpack and start `usr/bin/coldhex` (needs the Qt 6 libraries) |

The installer is not code-signed, so Windows SmartScreen may show a warning (*More info > Run anyway*).
`SHA256SUMS.txt` in each release lets you check the files.

ColdHex looks for a newer release at every start. A copy made by the Windows installer or the `.deb` package can
update itself (Linux asks for your password); the others show a link to the release.

### Probe drivers

| Probe | Windows | Linux |
|---|---|---|
| ST-Link | ST's official ST-LINK USB driver | Included in the `.deb` (USB rules) |
| J-Link | SEGGER's J-Link software | SEGGER's J-Link software; the `.deb` includes the USB rules |
| CMSIS-DAP | None | Included in the `.deb` (USB rules) |

**Help > System Check** shows whether a driver is missing.

<details>
<summary>More about J-Link probes</summary>

With SEGGER's software installed, ColdHex drives SEGGER's own J-Link Commander. The probe keeps its
driver, so Keil and other tools keep working. Lock and Unlock work too;
*connect under reset* is not available this way.

Without SEGGER's software a J-Link cannot be used.

Before it erases or programs, ColdHex checks that the wires are good and that the chip is not locked, because SEGGER's
software would otherwise remove the protection by itself and erase the chip.

Older J-Links and long wires can be unreliable above a few hundred kHz. If writing fails with
"Verification of RAMCode failed", or data comes back shifted, set the speed to 100 kHz.

</details>

## Quick start

1. Connect the probe to the board and to the computer. **Help > Wiring Guide** shows the signals.
2. Choose the chip under **Model**; typing a part of the name is enough.
3. Press **Connect**.
4. Open your firmware as **File 1**, and a second one as **File 2** if you need it. A `.bin` file also needs
   its start address.
5. Under **Data Source**, choose File 1, File 2 or both, and press **Program**.

Save the settings under **Profiles** to come back to the board with one click.

## How it works

ColdHex talks to ST-Link and CMSIS-DAP probes itself, in plain C++, and runs the flash algorithms of the chip
makers on the chip. No other program is needed. J-Links are driven through SEGGER's J-Link Commander.

### Supported chips

Chips with a Cortex-M0, M0+, M3, M4, M7, M23 or M33 core. On real hardware the project has tried the ones under
[Tested hardware](#tested-hardware); the others follow the documentation and data of the chip makers.

- **SWD only.** JTAG is not supported, so chips that offer nothing else are not either, such as TI's CC13xx and CC26xx.
- RP2040, RP2350, Infineon PSOC Control C3 and PSOC Edge need a CMSIS-DAP probe; an ST-Link cannot reach them.
- Not supported: STM32N6, NXP S32K3, TI CC23xx and CC27xx.

### Adding a chip

A chip that is not in the list can be added with a description file. Create it from the maker's CMSIS-Pack
with `target-gen`, a tool of the [probe-rs project](https://github.com/probe-rs/probe-rs), whose file format ColdHex reads:

```
target-gen pack <vendor>.pack <output-folder>
```

Then choose it with **Tools > Add Chip Description File...**.

## Building from source

You need a C++17 compiler, CMake 3.16 or newer and Qt 6.2 or newer. The project is built with MinGW on
Windows and GCC on Ubuntu 22.04.

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

<details>
<summary>Creating packages and releases</summary>

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
cd build && cpack
```

This creates the `.zip` on Windows and the `.deb` and `.tar.gz` on Linux. The Windows installer is made with
[Inno Setup](https://jrsoftware.org/isinfo.php) from `packaging/windows/coldhex.iss`.

GitHub Actions builds every push to `main` and `develop`. A tag `v<version>`, matching the version in
`CMakeLists.txt`, is published as a release; a tag with a dash, such as `v1.1.0-beta1`, as a pre-release.

</details>

## Project layout

```
src/
├── app/        Entry point
├── ui/         Windows and dialogs (Qt Widgets)
├── core/       Flash sequence, firmware files, chip data, settings
├── engine/     The engine, the J-Link connection and what they share
└── native/     Probe drivers, connection and flash programming in plain C++ (no Qt)
tests/          Automated tests, and hardware_* programs that need a board
resources/      Icons, style sheet, chip data
packaging/      Installer, Linux package files, third-party notices
```

## Contributing

Branch off `develop` as `feature/<name>` and open a pull request against `develop`; `main` holds released
versions only. Please make sure `ctest` passes, and describe what you changed and how you tested it.

## License

ColdHex is licensed under the [GNU Lesser General Public License v3.0](LICENSE), which refers to the
[GPL](COPYING). Qt, the chip data and other third-party components are listed in
[THIRD_PARTY_NOTICES.md](packaging/THIRD_PARTY_NOTICES.md).
