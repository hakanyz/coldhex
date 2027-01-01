#include "MockEngine.h"
#include "engine/RoutingEngine.h"
#include <QSignalSpy>
#include <QtTest>

class TestRoutingEngine : public QObject {
    Q_OBJECT

private:
    static TargetSettings settingsFor(const QString& probe) {
        TargetSettings t;
        t.chipName = "STM32F407VG";
        t.probeId = probe;
        return t;
    }

private slots:
    void anStLinkGoesToTheOwnEngine() {
        MockEngine own, jlink;
        RoutingEngine router(&own, &jlink);
        router.configureTarget(settingsFor("0483:3748"));
        router.eraseTarget();
        QCOMPARE(own.commands, (QStringList{"erase"}));
        QVERIFY(jlink.commands.isEmpty());
        QVERIFY(!router.usesJLink());
    }

    void aJLinkGoesToTheJLinkEngine() {
        MockEngine own, jlink;
        RoutingEngine router(&own, &jlink);
        router.configureTarget(settingsFor("1366:0101:004294967295"));
        router.eraseTarget();
        QVERIFY(own.commands.isEmpty());
        QCOMPARE(jlink.commands, (QStringList{"erase"}));
        QVERIFY(router.usesJLink());
        QCOMPARE(jlink.configured.size(), 1);
        QVERIFY(own.configured.isEmpty());
    }

    void withoutTheJLinkSoftwareTheOwnEngineExplains() {
        MockEngine own;
        RoutingEngine router(&own, nullptr);
        router.configureTarget(settingsFor("1366:0101"));
        router.eraseTarget();
        QCOMPARE(own.commands, (QStringList{"erase"}));
        QVERIFY(!router.usesJLink());
    }

    void connectingChoosesTheEngineByTheProbeToo() {
        // The flash sequence connects without configureTarget() first.
        MockEngine own, jlink;
        RoutingEngine router(&own, &jlink);
        router.connectTarget("STM32F407VG", 4000, "1366:0101");
        QCOMPARE(jlink.commands, (QStringList{"connect@4000"}));
        QVERIFY(own.commands.isEmpty());
    }

    void listsAndMemoryMapsComeFromTheOwnEngine() {
        MockEngine own, jlink;
        own.chips = {{"Family", "A", {}}};
        own.memory.regions = {{0, 2, true}};
        RoutingEngine router(&own, &jlink);
        QSignalSpy lists(&router, &IProgrammerEngine::chipListReady);
        router.configureTarget(settingsFor("1366:0101"));  // also while a J-Link is selected
        router.requestChipList();
        QCOMPARE(lists.size(), 1);
        QCOMPARE(lists[0][1].value<QList<ChipEntry>>().first().name, QString("A"));
        QCOMPARE(router.queryMemoryMap("X", {}).regions.first().size, uint64_t(2));
    }

    void everyKindOfCommandIsPassedOn() {
        MockEngine own, jlink;
        RoutingEngine router(&own, &jlink);
        router.configureTarget(settingsFor("1366:0101"));
        router.programFile("app.hex", 0x08000000, true);
        router.verifyFile("app.hex", 0x08000000);
        router.readMemory(0x08000000, 16, "out.bin");
        router.resetTarget();
        router.checkTargetConnection();
        QCOMPARE(jlink.commands.size(), 5);
        QVERIFY(jlink.commands.at(0).startsWith("program:app.hex"));
        QVERIFY(jlink.commands.at(1).startsWith("verify:app.hex"));
        QVERIFY(jlink.commands.at(2).startsWith("read:"));
        QCOMPARE(jlink.commands.at(3), QString("reset"));
        QCOMPARE(jlink.commands.at(4), QString("checkTarget"));
    }

    void switchingTheProbeClosesTheOldConnection() {
        MockEngine own, jlink;
        RoutingEngine router(&own, &jlink);
        QSignalSpy disconnected(&own, &IProgrammerEngine::disconnected);

        router.connectTarget("STM32F407VG", 4000, "0483:3748");
        own.finish(true);
        QVERIFY(router.isConnected());

        router.configureTarget(settingsFor("1366:0101"));  // another probe, another engine
        QVERIFY(!own.isConnected());
        QVERIFY(router.usesJLink());
        QVERIFY(!router.isConnected());  // the J-Link engine is not connected
    }

    void theStateAndTheSignalsAreThoseOfTheActiveEngine() {
        MockEngine own, jlink;
        RoutingEngine router(&own, &jlink);
        QSignalSpy finished(&router, &IProgrammerEngine::operationFinished);
        QSignalSpy progress(&router, &IProgrammerEngine::progressChanged);

        router.configureTarget(settingsFor("1366:0101"));
        router.eraseTarget();
        QVERIFY(router.isBusy());
        emit jlink.progressChanged(40, "Erasing 40%");
        jlink.finish(true);

        QVERIFY(!router.isBusy());
        QCOMPARE(progress.size(), 1);
        QCOMPARE(progress.at(0).at(0).toInt(), 40);
        QCOMPARE(finished.size(), 1);
        QVERIFY(finished.at(0).at(0).toBool());
    }

    void chipDataComesFromTheOwnEngine() {
        MockEngine own, jlink;
        MemoryRegion flash;
        flash.start = 0x08000000;
        flash.size = 0x100000;
        flash.nonVolatile = true;
        own.memory.regions << flash;
        RoutingEngine router(&own, &jlink);
        router.configureTarget(settingsFor("1366:0101"));
        QVERIFY(router.queryMemoryMap("X", QString()).isValid());
    }
};

QTEST_GUILESS_MAIN(TestRoutingEngine)
#include "tst_routingengine.moc"
