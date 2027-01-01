#include "engine/ChipMemory.h"
#include <QRegularExpression>
#include <QtTest>

class TestChipMemory : public QObject {
    Q_OBJECT

private:
    // "NVM: 0x08000000..0x08100000" for flash, "RAM: ..." for RAM, one region in each line.
    static ChipMemoryMap mapOf(const QString& text) {
        static const QRegularExpression region(R"((NVM|RAM): 0x([0-9a-f]+)\.\.0x([0-9a-f]+))");
        ChipMemoryMap map;
        for (auto it = region.globalMatch(text); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            const uint64_t start = m.captured(2).toULongLong(nullptr, 16);
            map.regions.append({start, m.captured(3).toULongLong(nullptr, 16) - start, m.captured(1) == "NVM"});
        }
        map.joinFlashBanks();
        return map;
    }

private slots:
    void knowsWhatIsFlash() {
        const ChipMemoryMap map = mapOf("NVM: 0x08000000..0x08100000\nRAM: 0x10000000..0x10010000\n"
                                        "NVM: 0x1fff7800..0x1fff7a10\nRAM: 0x20000000..0x2001c000\n");
        QCOMPARE(map.regions.size(), 4);
        QCOMPARE(map.mainFlash()->start, uint64_t(0x08000000));
        QCOMPARE(map.mainFlash()->size, uint64_t(0x100000));
        QCOMPARE(map.firstRam()->start, uint64_t(0x10000000));
        QVERIFY(map.flashContains(0x08008000, 0x4000));
        QVERIFY(!map.flashContains(0x080FFF00, 0x200));   // runs past the end of the flash
        QVERIFY(!map.flashContains(0x20000000, 16));      // RAM is not flash
        QVERIFY(!ChipMemoryMap().mainFlash());
    }

    // Chips where the biggest region is not the program flash.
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
        const ChipMemoryMap map = mapOf(output);
        QVERIFY(map.mainFlash());
        QCOMPARE(quint64(map.mainFlash()->start), start);
        QCOMPARE(quint64(map.mainFlash()->size), size);
    }

    void aProgramMaySpanTwoFlashBanks() {
        const ChipMemoryMap map = mapOf("NVM: 0x08100000..0x08200000 (1.0 MiB)\nNVM: 0x08000000..0x08100000 (1.0 MiB)\n");
        QVERIFY(map.flashContains(0x08000000, 0x180000));
        QVERIFY(!map.flashContains(0x08000000, 0x200001));
    }
};

QTEST_GUILESS_MAIN(TestChipMemory)
#include "tst_chipmemory.moc"
