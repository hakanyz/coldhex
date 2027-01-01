cmake_minimum_required(VERSION 3.16)

project(coldhex VERSION 1.1.0 LANGUAGES CXX)

# Shown in the program and in the package names: empty for a stable release, "-beta1" for a pre-release.
# The release tag must be v<version><suffix>, for example v1.0.0.
set(COLDHEX_VERSION_SUFFIX "")
set(COLDHEX_VERSION_FULL "${PROJECT_VERSION}${COLDHEX_VERSION_SUFFIX}")
# The Windows installer (packaging/windows/coldhex.iss) is built by the workflow and takes its version from here.
file(WRITE "${CMAKE_BINARY_DIR}/coldhex-version.txt" "${COLDHEX_VERSION_FULL}")

if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

# ColdHex's own probe drivers (ST-Link, CMSIS-DAP): plain C++, without Qt. NativeEngine uses them;
# they are to replace probe-rs step by step.
add_library(coldhex_native STATIC
    src/native/DebugProbe.h
    src/native/UsbPipe.h
    src/native/UsbPipe.cpp
    src/native/LinuxProbes.h
    src/native/LinuxProbes.cpp
    src/native/StLinkProbe.h
    src/native/StLinkProbe.cpp
    src/native/CmsisDapProbe.h
    src/native/CmsisDapProbe.cpp
    src/native/ChipAccess.h
    src/native/ChipAccess.cpp
    src/native/ArmTarget.h
    src/native/ArmTarget.cpp
    src/native/FlashAlgorithm.h
    src/native/FlashAlgorithm.cpp
    src/native/FlashProgrammer.h
    src/native/FlashProgrammer.cpp
    src/native/ReadProtection.h
    src/native/ReadProtection.cpp
    src/native/ZipArchive.h
    src/native/ZipArchive.cpp
)
set_target_properties(coldhex_native PROPERTIES AUTOMOC OFF AUTORCC OFF AUTOUIC OFF)
target_compile_options(coldhex_native PRIVATE -Wall -Wextra)
if(WIN32)
    target_sources(coldhex_native PRIVATE src/native/UsbPipeWindows.cpp)
    target_compile_definitions(coldhex_native PRIVATE UNICODE _UNICODE NOMINMAX)
    target_link_libraries(coldhex_native PUBLIC winusb hid setupapi cfgmgr32 ole32)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(coldhex_native PRIVATE src/native/UsbPipeLinux.cpp)
else()
    target_sources(coldhex_native PRIVATE src/native/UsbPipeStub.cpp)
endif()

set(SOURCES
    src/app/main.cpp
    src/ui/MainWindow.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.ui
    src/ui/HexMemoryModel.h
    src/ui/HexMemoryModel.cpp
    src/ui/ProfileCombo.h
    src/ui/ProfileCombo.cpp
    src/ui/Updater.h
    src/ui/Updater.cpp
    src/ui/ProfileTransferDialog.h
    src/ui/ProfileTransferDialog.cpp
    src/core/FirmwareTarget.h
    src/core/HexParser.h
    src/core/HexParser.cpp
    src/core/FlashCoordinator.h
    src/core/FlashCoordinator.cpp
    src/core/AppSettings.h
    src/core/AppSettings.cpp
    src/core/ProfileStore.h
    src/core/ProfileStore.cpp
    src/core/ProfileTransfer.h
    src/core/ProfileTransfer.cpp
    src/core/UpdateInfo.h
    src/core/UpdateInfo.cpp
    src/core/FileWatcher.h
    src/core/FileWatcher.cpp
    src/core/SlotValidator.h
    src/core/SlotValidator.cpp
    src/core/ChipCatalog.h
    src/core/ChipCatalog.cpp
    src/core/FirmwareFiles.h
    src/core/FirmwareFiles.cpp
    src/engine/ChipDescription.h
    src/engine/ChipDescription.cpp
    src/engine/BundledChips.h
    src/engine/BundledChips.cpp
    src/engine/ProbeRsLocator.h
    src/engine/JLinkCommands.h
    src/engine/JLinkCommands.cpp
    src/engine/JLinkLogProgress.h
    src/engine/JLinkLogProgress.cpp
    src/engine/JLinkLocator.h
    src/engine/JLinkLocator.cpp
    src/engine/JLinkEngine.h
    src/engine/JLinkEngine.cpp
    src/engine/RoutingEngine.h
    src/engine/RoutingEngine.cpp
    src/engine/NativeEngine.h
    src/engine/NativeEngine.cpp
    src/core/ChipDatabase.h
    src/core/ChipDatabase.cpp
    src/core/YamlNode.h
    src/core/YamlNode.cpp
    src/engine/ProbeRsLocator.cpp
    src/engine/UsbScanner.h
    src/engine/UsbScanner.cpp
    src/engine/ProbeInspector.h
    src/engine/ProbeInspector.cpp
    src/engine/SystemCheck.h
    src/engine/SystemCheck.cpp
    src/ui/SystemCheckDialog.h
    src/ui/ConsoleDock.h
    src/ui/ConsoleDock.cpp
    src/ui/OperationStatus.h
    src/ui/OperationStatus.cpp
    src/ui/ChipSelector.h
    src/ui/ChipSelector.cpp
    src/ui/ProbeSelector.h
    src/ui/ProbeSelector.cpp
    src/ui/HelpDialogs.h
    src/ui/HelpDialogs.cpp
    src/ui/SystemCheckDialog.cpp
    src/ui/Theme.h
    src/ui/Theme.cpp
    src/engine/IProgrammerEngine.h
    src/engine/ProbeRsEngine.h
    src/engine/ProbeRsEngine.cpp
    src/engine/FlashProgressParser.h
    src/engine/FlashProgressParser.cpp
    src/engine/ConnectionAdvice.h
    src/engine/ConnectionAdvice.cpp
)

qt_add_executable(coldhex
    MANUAL_FINALIZATION
    ${SOURCES}
    resources/coldhex.qrc
)

# Icons, the style sheet and other resources are listed in resources/coldhex.qrc (also used by the
# Designer for MainWindow.ui). The generated chip descriptions further below are added separately.
if(WIN32)
    set(COLDHEX_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/coldhex.ico")
    configure_file(resources/coldhex.rc.in ${CMAKE_CURRENT_BINARY_DIR}/coldhex.rc @ONLY)
    target_sources(coldhex PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/coldhex.rc)
endif()
target_compile_definitions(coldhex PRIVATE COLDHEX_VERSION="${COLDHEX_VERSION_FULL}")

# Chip descriptions in resources/chips are built into the executable (see resources/chips/README.md).
file(GLOB CHIP_YAMLS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/chips/*.yaml)
if(CHIP_YAMLS)
    qt_add_resources(coldhex "bundled_chips"
        PREFIX "/chips"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/chips"
        FILES ${CHIP_YAMLS}
    )
endif()

# Chip data for ColdHex's own engine (see resources/targets/README.md).
file(GLOB TARGET_YAMLS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/targets/*.yaml)
qt_add_resources(coldhex "native_targets"
    PREFIX "/targets"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources/targets"
    FILES ${TARGET_YAMLS}
)

target_include_directories(coldhex PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(coldhex PRIVATE
    coldhex_native
    Qt6::Widgets
    Qt6::Network
)

set_target_properties(coldhex PROPERTIES
    WIN32_EXECUTABLE TRUE
)

qt_finalize_executable(coldhex)

# The coldhex-flash helper (Rust, tools/coldhex-flash) reports real progress while erasing and
# programming. It is built with cargo and put next to the program. Without cargo, or with
# -DCOLDHEX_BUILD_FLASH_HELPER=OFF, ColdHex still works: it then uses the probe-rs command line
# alone and shows no percentage for those steps.
option(COLDHEX_BUILD_FLASH_HELPER "Build the coldhex-flash helper (needs cargo)" ON)
set(COLDHEX_FLASH_HELPER_EXE "")
if(COLDHEX_BUILD_FLASH_HELPER)
    find_program(COLDHEX_CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin")
    if(COLDHEX_CARGO)
        set(COLDHEX_FLASH_HELPER_DIR "${CMAKE_BINARY_DIR}/coldhex-flash-target")
        set(COLDHEX_FLASH_HELPER_EXE "${COLDHEX_FLASH_HELPER_DIR}/release/coldhex-flash${CMAKE_EXECUTABLE_SUFFIX}")
        add_custom_target(coldhex_flash_helper ALL
            COMMAND "${COLDHEX_CARGO}" build --release --locked
                    --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/tools/coldhex-flash/Cargo.toml"
                    --target-dir "${COLDHEX_FLASH_HELPER_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${COLDHEX_FLASH_HELPER_EXE}" "$<TARGET_FILE_DIR:coldhex>"
            COMMENT "Building the coldhex-flash helper"
            VERBATIM)
        add_dependencies(coldhex coldhex_flash_helper)
    else()
        message(STATUS "cargo not found: building without the coldhex-flash helper (no progress percentage)")
    endif()
endif()

# ---------------------------------------------------------------------------
# Installation and packaging
# ---------------------------------------------------------------------------
# A probe-rs executable can be shipped inside the package. Point this at a folder that
# contains it (probe-rs or probe-rs.exe); the packaging workflow downloads it for you.
set(COLDHEX_PROBE_RS_DIR "" CACHE PATH "Folder containing the probe-rs executable to ship with the package")

include(GNUInstallDirs)
if(WIN32)
    # Qt's deploy script puts the Qt DLLs in bin/, so the program lives there too.
    install(TARGETS coldhex RUNTIME DESTINATION bin)
    # Copies the Qt DLLs and plugins next to the program when the package is built.
    if(COMMAND qt_generate_deploy_app_script)
        qt_generate_deploy_app_script(TARGET coldhex OUTPUT_SCRIPT COLDHEX_DEPLOY_SCRIPT NO_UNSUPPORTED_PLATFORM_ERROR)
        install(SCRIPT ${COLDHEX_DEPLOY_SCRIPT})
    endif()
    set(COLDHEX_PROBE_RS_DEST "bin")
    set(COLDHEX_NOTICE_DEST ".")
else()
    install(TARGETS coldhex RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES packaging/linux/coldhex.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES resources/icons/coldhex.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)
    install(FILES resources/icons/coldhex.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
    install(FILES packaging/linux/69-coldhex.rules DESTINATION lib/udev/rules.d)
    # The program looks for probe-rs in ../lib/coldhex relative to its own folder.
    set(COLDHEX_PROBE_RS_DEST "lib/coldhex")
    set(COLDHEX_NOTICE_DEST "share/doc/coldhex")
endif()
install(FILES
    packaging/THIRD_PARTY_NOTICES.md
    packaging/licenses/Qt-LGPL-3.0.txt
    packaging/licenses/GPL-3.0.txt
    DESTINATION ${COLDHEX_NOTICE_DEST})

if(COLDHEX_FLASH_HELPER_EXE)
    install(PROGRAMS "${COLDHEX_FLASH_HELPER_EXE}" DESTINATION ${COLDHEX_PROBE_RS_DEST})
endif()

if(COLDHEX_PROBE_RS_DIR)
    find_program(COLDHEX_PROBE_RS_EXE NAMES probe-rs PATHS "${COLDHEX_PROBE_RS_DIR}" NO_DEFAULT_PATH REQUIRED)
    install(PROGRAMS "${COLDHEX_PROBE_RS_EXE}" DESTINATION ${COLDHEX_PROBE_RS_DEST})
    foreach(license LICENSE-MIT LICENSE-APACHE)
        if(EXISTS "${COLDHEX_PROBE_RS_DIR}/${license}")
            install(FILES "${COLDHEX_PROBE_RS_DIR}/${license}" DESTINATION ${COLDHEX_NOTICE_DEST}
                    RENAME "probe-rs-${license}")
        endif()
    endforeach()
endif()

set(CPACK_PACKAGE_NAME "coldhex")
set(CPACK_PACKAGE_VENDOR "ColdHex Project")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Flash and manage ARM Cortex-M microcontrollers")
set(CPACK_PACKAGE_VERSION ${COLDHEX_VERSION_FULL})
set(CPACK_PACKAGE_EXECUTABLES "coldhex;ColdHex")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "ColdHex")

if(WIN32)
    # .zip (portable). The installer is made by Inno Setup, see packaging/windows/coldhex.iss.
    set(CPACK_GENERATOR "ZIP")
else()
    # .deb and .tar.gz
    set(CPACK_GENERATOR "DEB;TGZ")
    # Debian writes a pre-release as 1.0.0~beta1, so that it sorts before 1.0.0.
    string(REPLACE "-" "~" COLDHEX_DEB_SUFFIX "${COLDHEX_VERSION_SUFFIX}")
    set(CPACK_DEBIAN_PACKAGE_VERSION "${PROJECT_VERSION}${COLDHEX_DEB_SUFFIX}")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "ColdHex Project")
    set(CPACK_DEBIAN_PACKAGE_SECTION "electronics")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "libudev1, libqt6svg6")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/postinst;${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/postrm")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
endif()
include(CPack)


option(COLDHEX_BUILD_TESTS "Build unit tests" ON)
if(COLDHEX_BUILD_TESTS)
    enable_testing()
    find_package(Qt6 REQUIRED COMPONENTS Test)

    add_executable(tst_nativeprobe tests/tst_nativeprobe.cpp)
    target_include_directories(tst_nativeprobe PRIVATE src)
    target_link_libraries(tst_nativeprobe PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_nativeprobe COMMAND tst_nativeprobe)

    add_executable(tst_nativeflash tests/tst_nativeflash.cpp)
    target_include_directories(tst_nativeflash PRIVATE src)
    target_link_libraries(tst_nativeflash PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_nativeflash COMMAND tst_nativeflash)

    add_executable(tst_chippack
        tests/tst_chippack.cpp
        src/core/ChipPack.h
        src/core/ChipPack.cpp
    )
    target_include_directories(tst_chippack PRIVATE src)
    target_link_libraries(tst_chippack PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_chippack COMMAND tst_chippack)

    add_executable(tst_readprotection tests/tst_readprotection.cpp)
    target_include_directories(tst_readprotection PRIVATE src)
    target_link_libraries(tst_readprotection PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_readprotection COMMAND tst_readprotection)

    add_executable(tst_chipdatabase
        tests/tst_chipdatabase.cpp
        src/core/ChipDatabase.h
        src/core/ChipDatabase.cpp
        src/core/YamlNode.h
        src/core/YamlNode.cpp
    )
    target_include_directories(tst_chipdatabase PRIVATE src)
    target_compile_definitions(tst_chipdatabase PRIVATE COLDHEX_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    target_link_libraries(tst_chipdatabase PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_chipdatabase COMMAND tst_chipdatabase)

    add_executable(tst_nativeengine
        tests/tst_nativeengine.cpp
        src/engine/IProgrammerEngine.h
        src/engine/NativeEngine.h
        src/engine/NativeEngine.cpp
        src/engine/ConnectionAdvice.h
        src/engine/ConnectionAdvice.cpp
        src/core/ChipDatabase.h
        src/core/ChipDatabase.cpp
        src/core/YamlNode.h
        src/core/YamlNode.cpp
        src/core/HexParser.h
        src/core/HexParser.cpp
    )
    target_include_directories(tst_nativeengine PRIVATE src)
    target_compile_definitions(tst_nativeengine PRIVATE COLDHEX_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    target_link_libraries(tst_nativeengine PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_nativeengine COMMAND tst_nativeengine)

    # These need a probe and a board, so they are only built on request and are not run by ctest.
    foreach(name hardware_nativeprobe hardware_nativeflash)
        add_executable(${name} EXCLUDE_FROM_ALL tests/${name}.cpp)
        target_include_directories(${name} PRIVATE src)
        target_link_libraries(${name} PRIVATE coldhex_native)
    endforeach()
    add_executable(hardware_nativeengine EXCLUDE_FROM_ALL
        tests/hardware_nativeengine.cpp
        src/engine/IProgrammerEngine.h
        src/engine/NativeEngine.h
        src/engine/NativeEngine.cpp
        src/engine/ConnectionAdvice.cpp
        src/core/ChipDatabase.cpp
        src/core/YamlNode.cpp
        src/core/HexParser.cpp
    )
    target_include_directories(hardware_nativeengine PRIVATE src)
    target_compile_definitions(hardware_nativeengine PRIVATE COLDHEX_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    target_link_libraries(hardware_nativeengine PRIVATE coldhex_native Qt6::Core)
    target_sources(hardware_nativeflash PRIVATE src/core/ChipPack.cpp)
    target_link_libraries(hardware_nativeflash PRIVATE Qt6::Core)

    add_executable(tst_flashcoordinator
        tests/tst_flashcoordinator.cpp
        tests/MockEngine.h
        src/core/FlashCoordinator.cpp
        src/core/FlashCoordinator.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_flashcoordinator PRIVATE src tests)
    target_link_libraries(tst_flashcoordinator PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_flashcoordinator COMMAND tst_flashcoordinator)

    add_executable(tst_hexparser
        tests/tst_hexparser.cpp
        src/core/HexParser.cpp
        src/core/HexParser.h
    )
    target_include_directories(tst_hexparser PRIVATE src)
    target_link_libraries(tst_hexparser PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_hexparser COMMAND tst_hexparser)

    add_executable(tst_appsettings
        tests/tst_appsettings.cpp
        src/core/AppSettings.cpp
        src/core/AppSettings.h
    )
    target_include_directories(tst_appsettings PRIVATE src)
    target_link_libraries(tst_appsettings PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_appsettings COMMAND tst_appsettings)

    add_executable(tst_filewatcher
        tests/tst_filewatcher.cpp
        src/core/FileWatcher.cpp
        src/core/FileWatcher.h
    )
    target_include_directories(tst_filewatcher PRIVATE src)
    target_link_libraries(tst_filewatcher PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_filewatcher COMMAND tst_filewatcher)

    add_executable(tst_updateinfo
        tests/tst_updateinfo.cpp
        src/core/UpdateInfo.cpp
        src/core/UpdateInfo.h
    )
    target_include_directories(tst_updateinfo PRIVATE src)
    target_link_libraries(tst_updateinfo PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_updateinfo COMMAND tst_updateinfo)

    add_executable(tst_profiletransfer
        tests/tst_profiletransfer.cpp
        src/core/ProfileTransfer.cpp
        src/core/ProfileTransfer.h
        src/core/ProfileStore.cpp
        src/core/ProfileStore.h
        src/core/SlotValidator.cpp
        src/core/SlotValidator.h
    )
    target_include_directories(tst_profiletransfer PRIVATE src)
    target_link_libraries(tst_profiletransfer PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_profiletransfer COMMAND tst_profiletransfer)

    add_executable(tst_profilestore
        tests/tst_profilestore.cpp
        src/core/ProfileStore.cpp
        src/core/ProfileStore.h
    )
    target_include_directories(tst_profilestore PRIVATE src)
    target_link_libraries(tst_profilestore PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_profilestore COMMAND tst_profilestore)

    add_executable(tst_slotvalidator
        tests/tst_slotvalidator.cpp
        src/core/SlotValidator.cpp
        src/core/SlotValidator.h
    )
    target_include_directories(tst_slotvalidator PRIVATE src)
    target_link_libraries(tst_slotvalidator PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_slotvalidator COMMAND tst_slotvalidator)

    add_executable(tst_probelist
        tests/tst_proberslist.cpp
        src/engine/ProbeRsEngine.cpp
    src/engine/FlashProgressParser.h
    src/engine/FlashProgressParser.cpp
        src/engine/ConnectionAdvice.cpp
        src/engine/ChipDescription.cpp
        src/engine/ProbeRsLocator.cpp
        src/engine/ProbeRsEngine.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_probelist PRIVATE src)
    target_link_libraries(tst_probelist PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_probelist COMMAND tst_probelist)

    add_executable(tst_chipcatalog
        tests/tst_chipcatalog.cpp
        src/core/ChipCatalog.cpp
        src/core/ChipCatalog.h
        src/engine/ProbeRsEngine.cpp
    src/engine/FlashProgressParser.h
    src/engine/FlashProgressParser.cpp
        src/engine/ConnectionAdvice.cpp
        src/engine/ChipDescription.cpp
        src/engine/ProbeRsLocator.cpp
        src/engine/ProbeRsEngine.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_chipcatalog PRIVATE src)
    target_link_libraries(tst_chipcatalog PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_chipcatalog COMMAND tst_chipcatalog)

    add_executable(tst_chipdescription
        tests/tst_chipdescription.cpp
        src/engine/ChipDescription.cpp
        src/engine/ChipDescription.h
    )
    target_include_directories(tst_chipdescription PRIVATE src)
    target_link_libraries(tst_chipdescription PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_chipdescription COMMAND tst_chipdescription)

    add_executable(tst_bundledchips
        tests/tst_bundledchips.cpp
        src/engine/BundledChips.cpp
        src/engine/BundledChips.h
    )
    target_include_directories(tst_bundledchips PRIVATE src)
    target_link_libraries(tst_bundledchips PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_bundledchips COMMAND tst_bundledchips)

    add_executable(tst_systemcheck
        tests/tst_systemcheck.cpp
        src/engine/SystemCheck.cpp
        src/engine/SystemCheck.h
        src/engine/UsbScanner.cpp
        src/engine/UsbScanner.h
        src/engine/ProbeRsEngine.cpp
    src/engine/FlashProgressParser.h
    src/engine/FlashProgressParser.cpp
        src/engine/ConnectionAdvice.cpp
        src/engine/ChipDescription.cpp
        src/engine/ProbeRsEngine.h
        src/engine/ProbeRsLocator.cpp
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_systemcheck PRIVATE src)
    target_link_libraries(tst_systemcheck PRIVATE coldhex_native Qt6::Core Qt6::Test)
    add_test(NAME tst_systemcheck COMMAND tst_systemcheck)

    add_executable(tst_usbscanner
        tests/tst_usbscanner.cpp
        src/engine/UsbScanner.cpp
        src/engine/UsbScanner.h
        src/engine/ProbeRsLocator.cpp
        src/engine/ProbeRsLocator.h
    )
    target_include_directories(tst_usbscanner PRIVATE src)
    target_link_libraries(tst_usbscanner PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_usbscanner COMMAND tst_usbscanner)

    add_executable(tst_connectionadvice
        tests/tst_connectionadvice.cpp
        src/engine/ConnectionAdvice.cpp
        src/engine/ConnectionAdvice.h
    )
    target_include_directories(tst_connectionadvice PRIVATE src)
    target_link_libraries(tst_connectionadvice PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_connectionadvice COMMAND tst_connectionadvice)

    add_executable(tst_firmwarefiles
        tests/tst_firmwarefiles.cpp
        src/core/FirmwareFiles.cpp
        src/core/FirmwareFiles.h
        src/core/HexParser.cpp
        src/core/HexParser.h
    )
    target_include_directories(tst_firmwarefiles PRIVATE src)
    target_link_libraries(tst_firmwarefiles PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_firmwarefiles COMMAND tst_firmwarefiles)

    add_executable(tst_theme
        tests/tst_theme.cpp
        src/ui/Theme.cpp
        src/ui/Theme.h
    )
    target_include_directories(tst_theme PRIVATE src)
    target_link_libraries(tst_theme PRIVATE Qt6::Widgets Qt6::Test)
    add_test(NAME tst_theme COMMAND tst_theme)

    add_executable(tst_jlink
        tests/tst_jlink.cpp
        src/engine/JLinkCommands.cpp
        src/engine/JLinkCommands.h
        src/engine/JLinkLocator.cpp
        src/engine/JLinkLocator.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_jlink PRIVATE src)
    target_link_libraries(tst_jlink PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_jlink COMMAND tst_jlink)

    add_executable(tst_probeinspector
        tests/tst_probeinspector.cpp
        src/engine/ProbeInspector.cpp
        src/engine/ProbeInspector.h
        src/engine/JLinkCommands.cpp
        src/engine/JLinkCommands.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_probeinspector PRIVATE src)
    target_link_libraries(tst_probeinspector PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_probeinspector COMMAND tst_probeinspector)

    add_executable(tst_jlinklogprogress
        tests/tst_jlinklogprogress.cpp
        src/engine/JLinkLogProgress.cpp
        src/engine/JLinkLogProgress.h
    )
    target_include_directories(tst_jlinklogprogress PRIVATE src)
    target_link_libraries(tst_jlinklogprogress PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_jlinklogprogress COMMAND tst_jlinklogprogress)

    add_executable(tst_routingengine
        tests/tst_routingengine.cpp
        tests/MockEngine.h
        src/engine/RoutingEngine.cpp
        src/engine/RoutingEngine.h
        src/engine/JLinkCommands.cpp
        src/engine/JLinkCommands.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_routingengine PRIVATE src tests)
    target_link_libraries(tst_routingengine PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_routingengine COMMAND tst_routingengine)

    add_executable(tst_flashprogressparser
        tests/tst_flashprogressparser.cpp
        src/engine/FlashProgressParser.cpp
        src/engine/FlashProgressParser.h
    )
    target_include_directories(tst_flashprogressparser PRIVATE src)
    target_link_libraries(tst_flashprogressparser PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tst_flashprogressparser COMMAND tst_flashprogressparser)

    add_executable(tst_operationstatus
        tests/tst_operationstatus.cpp
        tests/MockEngine.h
        src/ui/OperationStatus.cpp
        src/ui/OperationStatus.h
        src/core/FlashCoordinator.cpp
        src/core/FlashCoordinator.h
        src/engine/IProgrammerEngine.h
    )
    target_include_directories(tst_operationstatus PRIVATE src tests)
    target_link_libraries(tst_operationstatus PRIVATE Qt6::Widgets Qt6::Test)
    add_test(NAME tst_operationstatus COMMAND tst_operationstatus)
endif()
