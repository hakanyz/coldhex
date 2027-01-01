#include <QtTest>
#include <QTemporaryDir>
#include "core/ChipPack.h"
#include "native/ZipArchive.h"
#include <stdexcept>

using Bytes = std::vector<uint8_t>;

namespace {

const char* const kDescription = R"(<?xml version="1.0" encoding="UTF-8"?>
<package schemaVersion="1.7">
  <vendor>Maker</vendor>
  <name>Test_DFP</name>
  <releases><release version="2.1.0">New</release><release version="2.0.0">Old</release></releases>
  <devices>
    <family Dfamily="F4 Series" Dvendor="Maker:13">
      <processor Dcore="Cortex-M4" DcoreVersion="r0p1"/>
      <description>A memory is not an <b>element</b> here</description>
      <subFamily DsubFamily="F407">
        <processor Dclock="168000000"/>
        <memory id="IRAM1" start="0x20000000" size="0x20000" default="1"/>
        <memory id="IRAM2" start="0x10000000" size="0x10000" default="0"/>
        <algorithm name="Flash/OPT.FLM" start="0x1FFFC000" size="0x4" default="0"/>
        <device Dname="F407VE">
          <memory id="IROM1" start="0x08000000" size="0x80000" startup="1" default="1"/>
          <algorithm name="Flash\F4_512.FLM" start="0x08000000" size="0x80000" default="1"/>
          <algorithm name="Flash/F4_512.out" start="0x08000000" size="0x80000" default="1" style="IAR"/>
          <variant Dvariant="F407VETx"/>
          <variant Dvariant="F407VETxTR"/>
        </device>
        <device Dname="F407VG">
          <memory id="IROM1" start="0x08000000" size="0x100000" startup="1" default="1"/>
          <memory id="IRAM1" start="0x20000000" size="0x30000" default="1"/>
          <algorithm name="Flash/F4_1024.FLM" start="0x08000000" size="0x100000" default="1" RAMstart="0x20000000" RAMsize="0x4000"/>
          <variant Dvariant="F407VGBig">
            <memory id="IRAM1" start="0x20000000" size="0x50000" default="1"/>
          </variant>
        </device>
      </subFamily>
    </family>
    <family Dfamily="New style" Dvendor="Maker:13">
      <processor Pname="CM7" Dcore="Cortex-M7"/>
      <processor Pname="CM4" Dcore="Cortex-M4"/>
      <device Dname="H7">
        <memory name="Periph" access="rwp" start="0x40000000" size="0x1000"/>
        <memory Pname="CM4" name="Flash2" access="rx" start="0x08100000" size="0x100000" default="1"/>
        <memory Pname="CM7" name="Flash1" access="rx" start="0x08000000" size="0x100000" default="1" startup="1"/>
        <memory Pname="CM4" name="SRAM2" access="rwx" start="0x30000000" size="0x80000" default="1"/>
        <memory Pname="CM7" name="SRAM1" access="rwx" start="0x24000000" size="0x40000" default="1"/>
        <algorithm Pname="CM7" name="Flash/H7.FLM" start="0x08000000" size="0x200000" default="1"/>
      </device>
    </family>
  </devices>
</package>)";

Bytes bytes(const QByteArray& data) {
    return Bytes(data.begin(), data.end());
}

// qCompress() makes a size, a zlib header, the deflate data and a checksum. Only the data counts.
QByteArray deflate(const QByteArray& data, int level) {
    const QByteArray packed = qCompress(data, level);
    return packed.mid(6, packed.size() - 10);
}

void add16(QByteArray& out, quint32 value) {
    out.append(char(value));
    out.append(char(value >> 8));
}

void add32(QByteArray& out, quint32 value) {
    add16(out, value);
    add16(out, value >> 16);
}

struct ZipFile {
    QByteArray name;
    QByteArray data;
    bool packed;
};

QByteArray makeZip(const QList<ZipFile>& files) {
    QByteArray out, directory;
    for (const ZipFile& f : files) {
        const QByteArray content = f.packed ? deflate(f.data, 9) : f.data;
        QByteArray common;  // the part both headers share
        add16(common, 20);
        add16(common, 0);
        add16(common, f.packed ? 8 : 0);
        add32(common, 0);
        add32(common, native::ZipArchive::crc32(bytes(f.data)));
        add32(common, quint32(content.size()));
        add32(common, quint32(f.data.size()));
        add16(common, quint32(f.name.size()));
        add32(directory, 0x02014B50);
        add16(directory, 20);
        directory += common;
        add16(directory, 0);
        add16(directory, 0);
        add32(directory, 0);
        add32(directory, 0);
        add32(directory, quint32(out.size()));
        directory += f.name;
        add32(out, 0x04034B50);
        out += common;
        add16(out, 3);  // an extra field, which must be skipped
        out += f.name + "xyz" + content;
    }
    const quint32 offset = quint32(out.size());
    out += directory;
    add32(out, 0x06054B50);
    add32(out, 0);
    add16(out, quint32(files.size()));
    add16(out, quint32(files.size()));
    add32(out, quint32(directory.size()));
    add32(out, offset);
    add16(out, 7);
    return out + "comment";
}

QString writeFile(const QTemporaryDir& dir, const QString& name, const QByteArray& data) {
    QFile file(dir.filePath(name));
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) qFatal("cannot write %s", qPrintable(name));
    return file.fileName();
}

}  // namespace

class TestChipPack : public QObject {
    Q_OBJECT

private slots:
    void inflateUndoesWhatZlibPacked() {
        QList<QByteArray> samples{"a", QByteArray(100000, 'x'), QByteArray(kDescription).repeated(20)};
        QVERIFY(native::ZipArchive::inflate({0x03, 0x00}, 0).empty());  // qCompress() does not pack nothing
        QByteArray noise;
        quint32 seed = 1;
        for (int i = 0; i < 200000; ++i) {
            seed = seed * 1664525 + 1013904223;
            noise.append(char(i % 3 ? seed >> 24 : (seed >> 29) + 'a'));
        }
        samples << noise << noise.left(65536 * 2 + 1);
        for (const QByteArray& sample : samples) {
            for (int level : {0, 1, 6, 9}) {
                QVERIFY(native::ZipArchive::inflate(bytes(deflate(sample, level)), size_t(sample.size())) == bytes(sample));
            }
        }
    }

    void inflateSurvivesDamagedData() {
        const QByteArray sample = QByteArray(kDescription);
        const Bytes good = bytes(deflate(sample, 9));
        for (size_t i = 0; i < good.size(); ++i) {
            Bytes wrong = good;
            wrong[i] ^= uint8_t(1 + i % 255);
            try {
                QCOMPARE(native::ZipArchive::inflate(wrong, size_t(sample.size())).size(), size_t(sample.size()));
            } catch (const std::runtime_error&) {
            }
            const Bytes cut(good.begin(), good.begin() + long(i));
            QVERIFY_EXCEPTION_THROWN(native::ZipArchive::inflate(cut, size_t(sample.size())), std::runtime_error);
        }
    }

    void crcMatchesTheStandard() {
        QCOMPARE(native::ZipArchive::crc32(bytes("123456789")), 0xCBF43926u);
    }

    void readsChipsWithInheritedData() {
        QString error;
        const ChipPack pack = ChipPack::fromDescription(kDescription, &error);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(pack.vendor(), QString("Maker"));
        QCOMPARE(pack.name(), QString("Test_DFP"));
        QCOMPARE(pack.version(), QString("2.1.0"));
        QCOMPARE(pack.chips().size(), 4);

        const PackChip* ve = pack.findChip("f407ve");
        QVERIFY(ve);
        QCOMPARE(ve->vendor, QString("Maker"));
        QCOMPARE(ve->cores, QStringList{"Cortex-M4"});
        QCOMPARE(ve->memories.size(), 3);
        QCOMPARE(ve->algorithms.size(), 2);  // not the IAR one
        QCOMPARE(ve->mainFlash()->size, 0x80000u);
        QCOMPARE(ve->flashAlgorithm()->file, QString("Flash/F4_512.FLM"));
        QCOMPARE(ve->algorithmRam()->start, 0x20000000u);
        QCOMPARE(ve->algorithmRam()->size, 0x20000u);
        QCOMPARE(pack.findChip("F407VETxTR"), ve);
        QVERIFY(!pack.findChip("F407"));

        const PackChip* vg = pack.findChip("F407VG");
        QCOMPARE(vg->memories.size(), 3);  // its own IRAM1 replaces the one of the sub-family
        QCOMPARE(vg->algorithmRam()->size, 0x4000u);
        const PackChip* big = pack.findChip("F407VGBig");
        QVERIFY(big && big != vg);
        QCOMPARE(big->flashAlgorithm()->file, QString("Flash/F4_1024.FLM"));
    }

    void keepsTheCoresOfAChipApart() {
        const ChipPack pack = ChipPack::fromDescription(kDescription);
        const PackChip* h7 = pack.findChip("H7");
        QVERIFY(h7);
        QCOMPARE(h7->cores, (QStringList{"Cortex-M7", "Cortex-M4"}));
        QCOMPARE(h7->memories.size(), 4);  // without the peripherals
        QCOMPARE(h7->mainFlash()->start, 0x08000000u);
        QCOMPARE(h7->algorithmRam()->start, 0x24000000u);  // the RAM of the same core
    }

    void opensAPackFileAndAFolder() {
        QTemporaryDir dir;
        const QByteArray algorithm(5000, 'F');
        const QString file = writeFile(dir, QString::fromUtf8("Maker.Test_DFP \xCF\x80.pack"),
                                       makeZip({{"Docs/other.pdsc", "<package/>", false},
                                                {"Maker.Test_DFP.pdsc", kDescription, true},
                                                {"flash/f4_512.flm", algorithm, true}}));
        QString error;
        const ChipPack packed = ChipPack::open(file, &error);
        QVERIFY2(packed.chips().size() == 4, qPrintable(error));
        QCOMPARE(packed.readFile(packed.findChip("F407VE")->flashAlgorithm()->file), algorithm);
        QVERIFY(packed.readFile("Flash/missing.FLM", &error).isEmpty());
        QVERIFY(!error.isEmpty());

        QVERIFY(QDir(dir.path()).mkpath("folder/Flash"));
        const QString pdsc = writeFile(dir, "folder/Maker.Test_DFP.pdsc", kDescription);
        writeFile(dir, "folder/Flash/F4_512.FLM", algorithm);
        writeFile(dir, "secret.txt", "secret");
        const ChipPack unpacked = ChipPack::open(pdsc);
        QCOMPARE(unpacked.readFile("Flash/F4_512.FLM"), algorithm);
        QVERIFY(unpacked.readFile("../secret.txt").isEmpty());
        QVERIFY(unpacked.readFile("Flash/../../secret.txt").isEmpty());
    }

    void explainsWhatIsWrong() {
        QTemporaryDir dir;
        const auto errorOf = [&](const QByteArray& data) {
            QString error;
            const ChipPack pack = ChipPack::open(writeFile(dir, "test.pack", data), &error);
            return pack.chips().isEmpty() ? error : QString();
        };
        QVERIFY(errorOf("this is no archive").contains("not a ZIP"));
        QVERIFY(errorOf("").contains("not a ZIP"));
        QVERIFY(errorOf(makeZip({{"readme.txt", "hello", false}})).contains("no .pdsc"));
        QVERIFY(errorOf(makeZip({{"a.pdsc", "<package><devices><family>", true}})).contains("damaged"));
        QVERIFY(errorOf(makeZip({{"a.pdsc", "<package/>", true}})).contains("no chips"));
        QByteArray changed = makeZip({{"a.pdsc", kDescription, false}});
        changed[200] = '#';
        QVERIFY(errorOf(changed).contains("checksum"));
    }
};

QTEST_GUILESS_MAIN(TestChipPack)
#include "tst_chippack.moc"
