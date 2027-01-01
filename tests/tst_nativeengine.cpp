#include <QSet>
#include <QtTest>
#include <QSignalSpy>
#include <QTemporaryDir>
#include "engine/NativeEngine.h"

// The parts of the engine that need no probe. `hardware_nativeengine` tries the rest.
class TestNativeEngine : public QObject {
    Q_OBJECT

private:
    static QStringList folders() { return {COLDHEX_RESOURCES "/targets"}; }

private slots:
    void matchesProbeSelectors() {
        QVERIFY(NativeEngine::selectorMatches("", 0x0483, 0x3748, "X"));
        QVERIFY(NativeEngine::selectorMatches("0483:374B:066BFF", 0x0483, 0x374B, "066bff"));
        QVERIFY(NativeEngine::selectorMatches("0483:374B", 0x0483, 0x374B, "066BFF"));
        QVERIFY(NativeEngine::selectorMatches("1209:0001-0:0030", 0x1209, 0x0001, "0030"));
        QVERIFY(NativeEngine::selectorMatches("0483:3748:odd", 0x0483, 0x3748, ""));  // Windows shows no serial
        QVERIFY(!NativeEngine::selectorMatches("0483:374B:066BFF", 0x0483, 0x374B, "OTHER"));
        QVERIFY(!NativeEngine::selectorMatches("0483:3748", 0x0483, 0x374B, ""));
        QVERIFY(!NativeEngine::selectorMatches("nonsense", 0x0483, 0x374B, ""));
    }

    void readsFirmwareFiles() {
        QTemporaryDir dir;
        QFile file(dir.filePath("app.bin"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("\x01\x02\xFF");
        file.close();
        QString error;
        const auto firmware = NativeEngine::readFirmware(file.fileName(), 0x08004000, &error);
        QCOMPARE(int(firmware.size()), 1);
        QCOMPARE(firmware[0].address, 0x08004000u);
        QCOMPARE(firmware[0].data, (std::vector<uint8_t>{1, 2, 0xFF}));
        QVERIFY(NativeEngine::readFirmware(dir.filePath("missing.hex"), 0, &error).empty());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(NativeEngine::readFirmware(dir.filePath("photo.png"), 0, &error).empty());
        QVERIFY(!error.isEmpty());
    }

    void givesChipListAndMemoryMap() {
        NativeEngine engine(folders());
        QSignalSpy lists(&engine, &IProgrammerEngine::chipListReady);
        engine.requestChipList();
        QVERIFY(lists.wait(10000));
        QVERIFY(lists[0][0].toBool());
        const auto chips = lists[0][1].value<QList<ChipEntry>>();
        QVERIFY(chips.size() > 3900);
        QVERIFY(std::any_of(chips.begin(), chips.end(), [](const ChipEntry& c) { return c.name == "GD32F470ZG" && c.family == "GD32F4xx Series"; }));
        QVERIFY(std::any_of(chips.begin(), chips.end(), [](const ChipEntry& c) { return c.name == "Cortex-M4"; }));

        const ChipMemoryMap map = engine.queryMemoryMap("GD32F470ZG", {});
        QCOMPARE(map.mainFlash()->start, uint64_t(0x08000000));
        QCOMPARE(map.mainFlash()->size, uint64_t(0x100000));
        QVERIFY(!engine.queryMemoryMap("NOTACHIP", {}).isValid());
    }

    void namesTheCoreForSeggersSoftware() {
        NativeEngine engine(folders());
        QCOMPARE(engine.coreName("STM32F407VG", {}), QString("Cortex-M4"));
        QCOMPARE(engine.coreName("STM32F103C8", {}), QString("Cortex-M3"));
        QCOMPARE(engine.coreName("STM32G071RB", {}), QString("Cortex-M0"));
        QCOMPARE(engine.coreName("STM32H503CB", {}), QString("Cortex-M33"));
        QCOMPARE(engine.coreName("NOTACHIP", {}), QString("Cortex-M4"));
    }

    void listsOnlyWhatItCanConnectTo() {
        NativeEngine engine(folders() + QStringList{COLDHEX_RESOURCES "/chips"});
        QSignalSpy lists(&engine, &IProgrammerEngine::chipListReady);
        engine.requestChipList();
        QVERIFY(lists.wait(20000));
        QSet<QString> names;
        for (const ChipEntry& chip : lists[0][1].value<QList<ChipEntry>>()) names.insert(chip.name);
        for (const char* chip : {"STM32F407VG", "APM32F407VG", "GD32F470II", "STM32F103C8", "STM32G071RB", "STM32H743ZI", "STM32H503CB", "nRF52840_xxAA",
                                 "nRF5340_xxAA", "ATSAMD21G18A", "MSPM0G3507", "LPC55S69JBD100", "RP2040", "RP235x", "PSC3M3EDABQ1", "Cortex-M4"}) {
            QVERIFY2(names.contains(chip), chip);
        }
        for (const QString& name : names) {  // JTAG only, or steps that are missing
            QVERIFY2(!name.startsWith("CC13") && !name.startsWith("STM32N6") && !name.startsWith("S32K3"), qPrintable(name));
        }
    }

    void aConnectionNoticesWhenItsProbeIsGone() {
        const QStringList both{"0483:3748", "1366:0101:004294967295"};
        QVERIFY(NativeEngine::probeStillListed("0483:3748", both));
        QVERIFY(!NativeEngine::probeStillListed("0483:3748", {"1366:0101:004294967295"}));
        QVERIFY(NativeEngine::probeStillListed("", {"0483:3748"}));  // any probe will do
        QVERIFY(!NativeEngine::probeStillListed("", {}));
    }

    void showsProbesTheWayTheWindowNeedsThem() {
        using native::ProbeDescription;
        using native::ProbeFamily;
        ProbeDescription link{ProbeFamily::StLink, 0x0483, 0x374B, "066BFF", "STM32 STLink", "path", "WINUSB", false};
        ProbeDescription noDriver{ProbeFamily::StLink, 0x0483, 0x3748, "", "STM32 STLink", "", "", false};
        ProbeDescription dap{ProbeFamily::CmsisDap, 0x1209, 0x0001, "0030", "ColdHex Link", "path", "WINUSB", false};
        ProbeDescription hid{ProbeFamily::CmsisDap, 0x0D28, 0x0204, "1", "DAPLink CMSIS-DAP", "path", "HIDUSB", true};
        ProbeDescription jlink{ProbeFamily::JLink, 0x1366, 0x0101, "000069662500", "J-Link", "", "JLINKARM", false};
        const QList<ProbeInfo> list = NativeEngine::probesForList({link, noDriver, dap, hid, jlink});
        QCOMPARE(list.size(), 4);
        QCOMPARE(list[0].displayName, QString("STLink V2-1"));
        QCOMPARE(list[0].selector(), QString("0483:374B:066BFF"));
        QCOMPARE(list[1].selector(), QString("1209:0001:0030"));
        QCOMPARE(list[2].selector(), QString("0D28:0204:1"));
        QCOMPARE(list[3].selector(), QString("1366:0101:000069662500"));
        QVERIFY(NativeEngine::selectorMatches(list[1].selector(), 0x1209, 0x0001, "0030"));
    }

    void anUnknownProbeIsDescribedWithAnError() {
        NativeEngine engine(folders());
        QSignalSpy described(&engine, &NativeEngine::probeDescribed);
        engine.describeProbe("FFFF:FFFF");
        QVERIFY(described.wait(10000));
        QCOMPARE(described[0][2].toBool(), false);
        QVERIFY(!described[0][3].toString().isEmpty());
    }

    void aFailureEndsTheOperationProperly() {
        NativeEngine engine(folders());
        TargetSettings settings;
        settings.chipName = "STM32F407VG";
        settings.probeId = "FFFF:FFFF";  // no such probe
        engine.configureTarget(settings);
        QSignalSpy finished(&engine, &IProgrammerEngine::operationFinished);
        QSignalSpy connected(&engine, &IProgrammerEngine::connected);
        QVERIFY(engine.connectTarget("STM32F407VG", 1000, "FFFF:FFFF"));
        QVERIFY(engine.isBusy());
        QVERIFY(!engine.connectTarget("STM32F407VG", 1000, "FFFF:FFFF"));  // one at a time
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished[0][0].toBool(), false);
        QCOMPARE(connected[0][0].toBool(), false);
        QVERIFY(!engine.isBusy());
        QVERIFY(!engine.isConnected());

        engine.programFile("missing.bin", 0x08000000);  // refused before the probe is touched
        QVERIFY(finished.wait(1000));
        QCOMPARE(finished.last()[0].toBool(), false);
    }

    void aChipItCannotConnectToIsRefusedWithAReason() {
        NativeEngine engine(folders());
        TargetSettings settings;
        settings.chipName = "CC1312R";
        engine.configureTarget(settings);
        QStringList texts;
        connect(&engine, &IProgrammerEngine::logMessage, this, [&](const QString& text) { texts << text; });
        QSignalSpy finished(&engine, &IProgrammerEngine::operationFinished);
        engine.eraseTarget();
        QVERIFY(finished.wait(10000));
        QVERIFY(texts.join('\n').contains("JTAG"));
    }

    void canBeDestroyedWhileItWorks() {
        auto engine = std::make_unique<NativeEngine>(folders());
        engine->connectTarget("STM32F407VG", 1000, "FFFF:FFFF");
        engine.reset();
        QCoreApplication::processEvents();
    }
};

QTEST_GUILESS_MAIN(TestNativeEngine)
#include "tst_nativeengine.moc"
