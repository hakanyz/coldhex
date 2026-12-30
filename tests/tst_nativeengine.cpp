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
    void matchesTheProbeSelectorsOfProbeRs() {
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

    void jtagIsRefusedWithAReason() {
        NativeEngine engine(folders());
        TargetSettings settings;
        settings.chipName = "STM32F407VG";
        settings.protocol = DebugProtocol::Jtag;
        engine.configureTarget(settings);
        QStringList texts;
        connect(&engine, &IProgrammerEngine::logMessage, this, [&](const QString& text) { texts << text; });
        QSignalSpy finished(&engine, &IProgrammerEngine::operationFinished);
        engine.eraseTarget();
        QVERIFY(finished.wait(10000));
        QVERIFY(texts.join('\n').contains("SWD only"));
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
