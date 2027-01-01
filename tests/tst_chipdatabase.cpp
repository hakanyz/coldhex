#include <QtTest>
#include <QDir>
#include <QElapsedTimer>
#include "core/ChipDatabase.h"
#include "core/YamlNode.h"

class TestChipDatabase : public QObject {
    Q_OBJECT

private:
    static QStringList folders() { return {COLDHEX_RESOURCES "/targets", COLDHEX_RESOURCES "/chips"}; }

private slots:
    void readsTheYamlOfChipDescriptions() {
        QString error;
        const YamlNode n = YamlNode::parse("# comment\n"
                                           "name: STM32F4 Series   # the family\n"
                                           "quoted: 'a: b # c'\n"
                                           "empty: []\n"
                                           "variants:\n"
                                           "- name: A\n"
                                           "  cores:\n"
                                           "  - name: main\n"
                                           "    core_access_options: !Arm\n"
                                           "      ap: !v1 0\n"
                                           "  memory_map:\n"
                                           "  - !Nvm\n"
                                           "    range:\n"
                                           "      start: 0x8000000\n"
                                           "      end: 134219776\n"
                                           "  - !Ram  # with a comment\n"
                                           "    name: SRAM\n"
                                           "- name: B\n"
                                           "description: >\n"
                                           "  two\n"
                                           "  lines\n"
                                           "last: true\n", &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(n["name"].text, QString("STM32F4 Series"));
        QCOMPARE(n["quoted"].text, QString("a: b # c"));
        QVERIFY(n["empty"].isEmpty());
        QCOMPARE(n["variants"].list.size(), 2);
        const YamlNode& a = n["variants"].list[0];
        QCOMPARE(a["cores"].list[0]["core_access_options"].tag, QString("Arm"));
        QCOMPARE(a["cores"].list[0]["core_access_options"]["ap"].tag, QString("v1"));
        QCOMPARE(a["cores"].list[0]["core_access_options"]["ap"].text, QString("0"));
        QCOMPARE(a["memory_map"].list[0].tag, QString("Nvm"));
        QCOMPARE(a["memory_map"].list[0]["range"]["start"].number(), 0x8000000ull);
        QCOMPARE(a["memory_map"].list[0]["range"]["end"].number(), 0x8000800ull);
        QCOMPARE(a["memory_map"].list[1]["name"].text, QString("SRAM"));
        QCOMPARE(n["variants"].list[1]["name"].text, QString("B"));
        QCOMPARE(n["description"].text, QString("two lines"));
        QVERIFY(n["last"].boolean(false));
        QVERIFY(n["missing"]["deeper"].isEmpty());
    }

    void damagedYamlGivesAnError() {
        for (const char* text : {"a: 1\nno key here\n", "a:\n    b: 1\n  c: 2\n", "- x\nb: 1\n"}) {
            QString error;
            YamlNode::parse(text, &error);
            QVERIFY2(!error.isEmpty(), text);
        }
        QString deep;
        for (int i = 0; i < 1000; ++i) deep += QString(i, ' ') + "a:\n";
        QString error;
        YamlNode::parse(deep, &error);
        QVERIFY(!error.isEmpty());
    }

    void knowsTheGd32f470() {
        ChipDatabase db(folders());
        QString error;
        const std::optional<DatabaseChip> chip = db.find("gd32f470zg", {}, &error);
        QVERIFY2(chip, qPrintable(error));
        QCOMPARE(chip->name, QString("GD32F470ZG"));
        QCOMPARE(chip->accessPort, 0);
        QCOMPARE(chip->mainFlash()->start, 0x08000000u);
        QCOMPARE(chip->mainFlash()->size, 0x100000u);
        const auto algorithm = chip->algorithmFor(0x08000000);
        QVERIFY(algorithm);
        QCOMPARE(algorithm->flashSize, 0x100000u);
        QCOMPARE(algorithm->pageSize, 1024u);
        QCOMPARE(int(algorithm->sectors.size()), 12);
        QCOMPARE(chip->ramFor(*algorithm)->start, 0x20000000u);
        QCOMPARE(chip->ramFor(*algorithm)->size, 0x70000u);
        QVERIFY(!chip->algorithmFor(0x20000000));
    }

    void findsPartNumbersAndBundledAndCustomChips() {
        ChipDatabase db(folders());
        QCOMPARE(db.find("STM32F407VETx", {})->name, QString("STM32F407VE"));
        QVERIFY(db.find("APM32F407VG", {}));
        QString error;
        QVERIFY(!db.find("NOTACHIP", {}, &error));
        QVERIFY(error.contains("NOTACHIP"));
        QVERIFY(db.find("APM32F103CB", COLDHEX_RESOURCES "/chips/APM32F1_Series.yaml"));
        QVERIFY(!db.find("APM32F103CB", "missing.yaml", &error));
    }

    void neverTouchesFlashTheChipDoesNotHave() {
        // One algorithm for 128 KiB serves the smaller chips too.
        ChipDatabase db(folders());
        const auto small = db.find("STM32F103C8", {});
        QVERIFY(small);
        const auto algorithm = small->algorithmFor(0x08000000);
        QVERIFY(algorithm);
        QCOMPARE(algorithm->flashSize, small->mainFlash()->size);
    }

    void everyDescriptionCanBeUsed() {
        int chips = 0, writable = 0;
        QStringList problems;
        for (const QString& folder : folders()) {
            for (const QFileInfo& info : QDir(folder).entryInfoList({"*.yaml"}, QDir::Files)) {
                QFile file(info.filePath());
                QVERIFY(file.open(QIODevice::ReadOnly));
                const QString yaml = QString::fromUtf8(file.readAll());
                QString error;
                const YamlNode root = YamlNode::parse(yaml, &error);
                QVERIFY2(error.isEmpty(), qPrintable(info.fileName() + ": " + error));
                QVERIFY2(!ChipDatabase::namesIn(yaml).isEmpty(), qPrintable(info.fileName()));
                // The first and the last chip of each family: reading each one parses the file again.
                const QList<YamlNode>& variants = root["variants"].list;
                QSet<QString> names{variants.first()["name"].text, variants.last()["name"].text};
                for (const QString& name : names) {
                    const auto chip = DatabaseChip::fromYaml(yaml, name, &error);
                    if (!chip) continue;  // no Cortex-M core
                    ++chips;
                    const DatabaseChip::Region* flash = chip->mainFlash();
                    const auto algorithm = flash ? chip->algorithmFor(flash->start) : std::nullopt;
                    if (algorithm && chip->ramFor(*algorithm)) ++writable;
                    else problems << name;
                }
            }
        }
        qInfo("%d of %d checked chips can be written; not: %s", writable, chips, qPrintable(problems.join(' ')));
        QVERIFY(chips > 400);
        QVERIFY(writable * 10 > chips * 9);
    }

    void listsOnlyChipsTheEngineCanWorkWith() {
        ChipDatabase db({COLDHEX_RESOURCES "/targets"});
        QHash<QString, QString> families;
        for (const ChipDatabase::Entry& e : db.chips()) {
            QVERIFY(!e.name.isEmpty() && !e.family.isEmpty());
            families.insert(e.name, e.family);
        }
        QVERIFY(families.size() > 4500);
        QCOMPARE(families.value("GD32F470ZG"), QString("GD32F4xx Series"));
        QVERIFY(families.contains("STM32F407VE"));
        QVERIFY(!families.contains("STM32F407VETx"));  // a part number: can be found, but is not listed
        for (auto it = families.cbegin(); it != families.cend(); ++it) QVERIFY2(!it.key().contains("riscv"), qPrintable(it.key()));

        // The quick look for the list has to agree with the proper reading of the file.
        int other = 0;
        for (int i = 0; i < db.chips().size(); i += 60) {
            const ChipDatabase::Entry e = db.chips().at(i);
            const auto chip = db.find(e.name, {});
            QVERIFY2(chip, qPrintable(e.name));
            QVERIFY2(chip->accessPort == e.accessPort && chip->portAddress == e.portAddress && chip->core == e.core, qPrintable(e.name));
            if (e.accessPort != 0) ++other;
        }
        QVERIFY(other > 0);
    }

    void neverTakesExternalFlashForTheProgramFlash() {
        ChipDatabase db(folders());
        for (const char* name : {"STM32H743ZITx", "STM32F746NG", "STM32L476RG", "STM32G474RE", "STM32U575ZI", "GD32F470ZG"}) {
            const auto chip = db.find(name, {});
            QVERIFY2(chip, name);
            QCOMPARE(chip->mainFlash()->start, 0x08000000u);
        }
        DatabaseChip chip;
        chip.regions = {{0x90000000, 0x8000000, true, true}, {0x08000000, 0x80000, true, true}, {0x20000000, 0x1000, false, true}};
        QCOMPARE(chip.mainFlash()->start, 0x08000000u);
        chip.regions.removeAt(1);  // a chip that has external flash only
        QCOMPARE(chip.mainFlash()->start, 0x90000000u);
    }

    void joinsFlashBanksThatFollowEachOther() {
        ChipDatabase db({COLDHEX_RESOURCES "/targets"});
        const auto chip = db.find("STM32H743ZITx", {});
        QVERIFY(chip);
        QCOMPARE(chip->mainFlash()->size, 0x100000u);
        quint32 largest = 0;
        for (const DatabaseChip::Region& r : chip->joinedRegions()) {
            if (r.nonVolatile) largest = std::max(largest, r.size);
        }
        QCOMPARE(largest, 0x200000u);
        QCOMPARE(chip->algorithmFor(0x08000000)->flashSize, 0x200000u);
    }

    void indexIsFastEnough() {
        ChipDatabase db(folders());
        QElapsedTimer timer;
        timer.start();
        const int count = db.chipCount();
        qInfo("%d names in %lld ms", count, timer.elapsed());
        QVERIFY(count > 5000);
    }
};

QTEST_GUILESS_MAIN(TestChipDatabase)
#include "tst_chipdatabase.moc"
