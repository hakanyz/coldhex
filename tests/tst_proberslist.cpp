#include "engine/ProbeRsEngine.h"
#include <QtTest>

class TestProbeList : public QObject {
    Q_OBJECT

private slots:
    void parsesProbeWithoutSerial() {
        const QString out = "The following debug probes were found:\n[0]: STLink V2 -- 0483:3748: (ST-LINK)\n";
        const auto probes = ProbeRsEngine::parseProbeList(out);
        QCOMPARE(probes.size(), 1);
        QCOMPARE(probes[0].displayName, QString("STLink V2"));
        QCOMPARE(probes[0].vendorId, QString("0483"));
        QCOMPARE(probes[0].productId, QString("3748"));
        QVERIFY(probes[0].serialNumber.isEmpty());
        QCOMPARE(probes[0].selector(), QString("0483:3748"));
    }

    void parsesProbeWithSerial() {
        const QString out = "The following debug probes were found:\n[0]: J-Link -- 1366:0101:000123456789 (J-Link)\n";
        const auto probes = ProbeRsEngine::parseProbeList(out);
        QCOMPARE(probes.size(), 1);
        QCOMPARE(probes[0].selector(), QString("1366:0101:000123456789"));
    }

    void parsesMultipleProbes() {
        const QString out =
            "The following debug probes were found:\r\n"
            "[0]: STLink V2 -- 0483:3748: (ST-LINK)\r\n"
            "[1]: CMSIS-DAP -- 0d28:0204:ABCDEF (CMSIS-DAP)\r\n";
        const auto probes = ProbeRsEngine::parseProbeList(out);
        QCOMPARE(probes.size(), 2);
        QCOMPARE(probes[1].selector(), QString("0D28:0204:ABCDEF"));
    }

    void ignoresHeaderAndEmptyOutput() {
        QVERIFY(ProbeRsEngine::parseProbeList("").isEmpty());
        QVERIFY(ProbeRsEngine::parseProbeList("No debug probes were found.\n").isEmpty());
        QVERIFY(ProbeRsEngine::parseProbeList("The following debug probes were found:\n").isEmpty());
    }

    void buildsTargetArguments() {
        TargetSettings t;
        t.chipName = "STM32F407VG";
        t.speedKhz = 2000;
        t.probeId = "0483:3748";
        const QStringList args = ProbeRsEngine::targetArgsFor(t);

        QCOMPARE(args, (QStringList{"--chip", "STM32F407VG", "--non-interactive", "--protocol", "swd",
                                    "--speed", "2000", "--probe", "0483:3748"}));
    }

    void targetArgumentsReflectProtocolResetAndDescription() {
        TargetSettings t;
        t.chipName = "APM32F103CB";
        t.speedKhz = 0;
        t.protocol = DebugProtocol::Jtag;
        t.connectUnderReset = true;
        t.chipDescriptionPath = "C:/chips/apm32.yaml";
        const QStringList args = ProbeRsEngine::targetArgsFor(t);

        QVERIFY(args.contains("jtag"));
        QVERIFY(!args.contains("swd"));
        QVERIFY(args.contains("--connect-under-reset"));
        QVERIFY(!args.contains("--speed"));
        QVERIFY(!args.contains("--probe"));
        const int i = args.indexOf("--chip-description-path");
        QVERIFY(i >= 0);
        QCOMPARE(args.at(i + 1), QString("C:/chips/apm32.yaml"));
    }

    void pingArgumentsNeverAssertReset() {
        TargetSettings t;
        t.chipName = "STM32F407VG";
        t.speedKhz = 1000;
        t.probeId = "0483:3748";
        t.connectUnderReset = true;

        const QStringList ramArgs = ProbeRsEngine::pingArgsFor(t, 0x20000000, true);
        QCOMPARE(ramArgs.first(), QString("read"));
        QVERIFY(!ramArgs.contains("--connect-under-reset"));
        QVERIFY(ramArgs.contains("b32"));
        QVERIFY(ramArgs.contains("0x20000000"));

        const QStringList infoArgs = ProbeRsEngine::pingArgsFor(t, 0, false);
        QCOMPARE(infoArgs.first(), QString("info"));
        QVERIFY(!infoArgs.contains("--connect-under-reset"));
    }

    void helperArgumentsSelectChipProbeProtocolAndSpeed() {
        TargetSettings t;
        t.chipName = "STM32F407VG";
        t.speedKhz = 15000;
        t.probeId = "0483:3748";
        const QStringList args = ProbeRsEngine::helperTargetArgsFor(t);
        QCOMPARE(args, (QStringList{"--chip", "STM32F407VG", "--protocol", "swd", "--speed", "15000",
                                    "--probe", "0483:3748"}));
        QVERIFY(!args.contains("--non-interactive"));  // an option of the probe-rs tool only

        t.protocol = DebugProtocol::Jtag;
        t.connectUnderReset = true;
        t.chipDescriptionPath = "C:/chips/apm.yaml";
        const QStringList more = ProbeRsEngine::helperTargetArgsFor(t);
        QVERIFY(more.contains("jtag"));
        QVERIFY(more.contains("--connect-under-reset"));
        QVERIFY(more.contains("--chip-description-path"));
    }

    void externalFlashIsNotTheProgramFlash() {
        // What probe-rs 0.32 says about an STM32H743.
        const ChipMemoryMap map = ProbeRsEngine::parseChipInfo("NVM: 0x08000000..0x08100000 (1.0 MiB)\n"
                                                              "RAM: 0x20000000..0x20020000 (128.0 KiB)\n"
                                                              "NVM: 0x90000000..0x98000000 (128.0 MiB)\n"
                                                              "NVM: 0xa0000000..0xc0000000 (512.0 MiB)\n");
        QCOMPARE(map.mainFlash()->start, uint64_t(0x08000000));
    }

    void helperFormatFollowsTheFileExtension() {
        QCOMPARE(ProbeRsEngine::helperFormat("app.hex"), QString("hex"));
        QCOMPARE(ProbeRsEngine::helperFormat("APP.IHEX"), QString("hex"));
        QCOMPARE(ProbeRsEngine::helperFormat("app.bin"), QString("bin"));
        QCOMPARE(ProbeRsEngine::helperFormat("app.elf"), QString("elf"));
        QCOMPARE(ProbeRsEngine::helperFormat("app.axf"), QString("elf"));
        QVERIFY(ProbeRsEngine::helperFormat("app.txt").isEmpty());  // probe-rs decides for these
    }

    void aConnectionNoticesWhenItsProbeIsGone() {
        const QStringList both{"0483:3748", "1366:0101:004294967295"};
        QVERIFY(ProbeRsEngine::probeStillListed("0483:3748", both));
        QVERIFY(ProbeRsEngine::probeStillListed("1366:0101:004294967295", both));
        QVERIFY(!ProbeRsEngine::probeStillListed("0483:3748", {"1366:0101:004294967295"}));
        QVERIFY(!ProbeRsEngine::probeStillListed("0483:3748", {}));
    }

    void aConnectionWithoutAChosenProbeNeedsAnyProbe() {
        QVERIFY(ProbeRsEngine::probeStillListed("", {"0483:3748"}));
        QVERIFY(!ProbeRsEngine::probeStillListed("", {}));
    }

    void helperFormatArgumentsAddTheBaseAddressOnlyForBinFiles() {
        QCOMPARE(ProbeRsEngine::helperFormatArgs("app.hex", 0x08008000), (QStringList{"--format", "hex"}));
        QCOMPARE(ProbeRsEngine::helperFormatArgs("app.bin", 0x08008000),
                 (QStringList{"--format", "bin", "--base-address", "0x08008000"}));
        QVERIFY(ProbeRsEngine::helperFormatArgs("app.txt", 0).isEmpty());
    }

    void parsesChipInfoMemoryRegions() {
        const QString out =
            "STM32F407VG\n"
            "Cores (1):\n"
            "    - main (Armv7em)\n"
            "NVM: 0x08000000..0x08100000 (1.0 MiB)\n"
            "RAM: 0x10000000..0x10010000 (64.0 KiB)\n"
            "NVM: 0x1fff7800..0x1fff7a10 (528 B)\n"
            "RAM: 0x20000000..0x2001c000 (112.0 KiB)\n";
        const ChipMemoryMap map = ProbeRsEngine::parseChipInfo(out);

        QCOMPARE(map.regions.size(), 4);
        QVERIFY(map.mainFlash());
        QCOMPARE(map.mainFlash()->start, uint64_t(0x08000000));
        QCOMPARE(map.mainFlash()->size, uint64_t(0x100000));
        QCOMPARE(map.firstRam()->start, uint64_t(0x10000000));
        QVERIFY(map.flashContains(0x08008000, 0x4000));
        QVERIFY(!map.flashContains(0x080FFF00, 0x200));   // runs past the end of the flash
        QVERIFY(!map.flashContains(0x20000000, 16));      // RAM is not flash
        QVERIFY(ProbeRsEngine::parseChipInfo("Error: unknown chip\n").regions.isEmpty());
    }

    // Output of probe-rs 0.32.0 for chips where the biggest region is not the program flash.
    void findsTheProgramFlash_data() {
        QTest::addColumn<QString>("output");
        QTest::addColumn<quint64>("start");
        QTest::addColumn<quint64>("size");
        QTest::newRow("STM32H743ZI: two banks, external flash")
            << "NVM: 0x08000000..0x08100000 (1.0 MiB)\nNVM: 0x08100000..0x08200000 (1.0 MiB)\nRAM: 0x20000000..0x20020000 (128.0 KiB)\n"
               "NVM: 0x60000000..0x64000000 (64.0 MiB)\nNVM: 0x90000000..0x98000000 (128.0 MiB)\nNVM: 0xa0000000..0xc0000000 (512.0 MiB)\n"
            << quint64(0x08000000) << quint64(0x200000);
        QTest::newRow("AT32F403ACET7: external flash below 0x20000000")
            << "NVM: 0x08000000..0x08080000 (512.0 KiB)\nNVM: 0x1ffff800..0x1ffff830 (48 B)\nNVM: 0x08400000..0x09400000 (16.0 MiB)\n"
            << quint64(0x08000000) << quint64(0x80000);
        QTest::newRow("STM32H562IG: the flash at a second address")
            << "NVM: 0x08000000..0x08080000 (512.0 KiB)\nNVM: 0x08080000..0x08100000 (512.0 KiB)\nNVM: 0x08fff000..0x08fff800 (2.0 KiB)\n"
               "NVM: 0x0c000000..0x0c100000 (1.0 MiB)\n"
            << quint64(0x08000000) << quint64(0x100000);
        QTest::newRow("LPC54605J256: starts at 0")
            << "NVM: 0x00000000..0x00040000 (256.0 KiB)\nNVM: 0x10000000..0x11000000 (16.0 MiB)\n" << quint64(0) << quint64(0x40000);
        QTest::newRow("CY8C6244AZI: small special areas behind it")
            << "NVM: 0x10000000..0x10040000 (256.0 KiB)\nNVM: 0x16000800..0x16001000 (2.0 KiB)\nNVM: 0x18000000..0x20000000 (128.0 MiB)\n"
               "NVM: 0x90700000..0x90700400 (1.0 KiB)\n"
            << quint64(0x10000000) << quint64(0x40000);
        QTest::newRow("TLE9893: a small boot area in front")
            << "NVM: 0x11000000..0x11006000 (24.0 KiB)\nNVM: 0x12002000..0x12040000 (248.0 KiB)\n" << quint64(0x12002000) << quint64(0x3e000);
        QTest::newRow("MIMXRT1015: external flash only")
            << "NVM: 0x60000000..0x61000000 (16.0 MiB)\n" << quint64(0x60000000) << quint64(0x1000000);
    }

    void findsTheProgramFlash() {
        QFETCH(QString, output);
        QFETCH(quint64, start);
        QFETCH(quint64, size);
        const ChipMemoryMap map = ProbeRsEngine::parseChipInfo(output);
        QVERIFY(map.mainFlash());
        QCOMPARE(quint64(map.mainFlash()->start), start);
        QCOMPARE(quint64(map.mainFlash()->size), size);
    }

    void aProgramMaySpanTwoFlashBanks() {
        const ChipMemoryMap map = ProbeRsEngine::parseChipInfo("NVM: 0x08100000..0x08200000 (1.0 MiB)\nNVM: 0x08000000..0x08100000 (1.0 MiB)\n");
        QVERIFY(map.flashContains(0x08000000, 0x180000));
        QVERIFY(!map.flashContains(0x08000000, 0x200001));
    }
};

QTEST_GUILESS_MAIN(TestProbeList)
#include "tst_proberslist.moc"
