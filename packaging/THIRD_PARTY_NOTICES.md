# Third-party software shipped with ColdHex

ColdHex's installers include the following components. Their licence texts are
available from the projects listed here or in this package.

## Qt 6 (GNU LGPL v3)

ColdHex uses the Qt toolkit (Qt Core, Gui, Widgets and the libraries they need) under the
terms of the GNU Lesser General Public License version 3. Qt is © The Qt Company Ltd. and
other contributors, and is dynamically linked: the Qt libraries are separate files
(`Qt6*.dll` / `libQt6*.so`) that you may replace with another build of the same Qt version.

- Licence texts: `Qt-LGPL-3.0.txt` and `GPL-3.0.txt` (the LGPL refers to the GPL)
- Qt source code: https://download.qt.io/official_releases/qt/ and https://code.qt.io
- The Windows packages are built with the Qt version named in `.github/workflows/build.yml`.
  The Linux packages use the Qt 6 libraries of the Linux distribution.
- More information: https://www.qt.io/licensing

## Chip data of the probe-rs project (MIT or Apache-2.0)

The files in `resources/targets`, which are built into the program, come from the probe-rs project
(Copyright (c) 2019 probe-rs, https://github.com/probe-rs/probe-rs) and are dual-licensed under the
MIT and Apache-2.0 licences (`chip-data-LICENSE-MIT`, `chip-data-LICENSE-APACHE` in this package).
They contain flash algorithms from the CMSIS-Packs of the chip makers. What ColdHex's own C++ code in
`src/native` knows about the USB commands of the ST-Link and about the special connection steps of some
chips was checked against the same project. No part of its program is shipped with ColdHex.

## Chip descriptions for Geehy APM32 devices

The files in `resources/chips` were generated with probe-rs `target-gen` from Geehy's
CMSIS-Packs. https://www.keil.arm.com/packs/
