#include <QtTest>
#include "native/FlashAlgorithm.h"
#include "native/FlashProgrammer.h"
#include <cstring>
#include <map>

using namespace native;
using Bytes = std::vector<uint8_t>;

namespace {

void put32(Bytes& out, size_t at, uint32_t value) {
    if (out.size() < at + 4) out.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) out[at + i] = uint8_t(value >> (8 * i));
}

void put16(Bytes& out, size_t at, uint16_t value) {
    if (out.size() < at + 2) out.resize(at + 2, 0);
    out[at] = uint8_t(value);
    out[at + 1] = uint8_t(value >> 8);
}

// Builds a small .FLM file: 64 bytes of code, 4 bytes of data, and a flash with 4 sectors of
// 16 KiB, 1 of 64 KiB and 1 of 128 KiB (the first 256 KiB of an STM32F4).
Bytes makeFlm(bool withProgramPage = true) {
    Bytes names{0};
    std::map<std::string, uint32_t> nameAt;
    for (const char* n : {"PrgCode", "PrgData", "DevDscr", ".symtab", ".strtab", "Init", "UnInit", "EraseSector",
                          "ProgramPage", "FlashDevice"}) {
        nameAt[n] = uint32_t(names.size());
        names.insert(names.end(), n, n + std::strlen(n) + 1);
    }

    Bytes code(64);
    for (size_t i = 0; i < code.size(); ++i) code[i] = uint8_t(i);
    const Bytes data{0xAA, 0xBB, 0xCC, 0xDD};

    Bytes device(4256, 0);
    std::memcpy(device.data() + 2, "Test flash", 10);
    put32(device, 132, 0x08000000);
    put32(device, 136, 0x40000);
    put32(device, 140, 1024);
    device[148] = 0xFF;
    put32(device, 152, 100);
    put32(device, 156, 6000);
    const uint32_t groups[][2] = {{0x4000, 0}, {0x10000, 0x10000}, {0x20000, 0x20000}, {0xFFFFFFFF, 0xFFFFFFFF}};
    for (int i = 0; i < 4; ++i) {
        put32(device, 160 + 8 * i, groups[i][0]);
        put32(device, 164 + 8 * i, groups[i][1]);
    }

    Bytes symbols(16, 0);
    const auto symbol = [&](const char* name, uint32_t value) {
        const size_t at = symbols.size();
        put32(symbols, at, nameAt[name]);
        put32(symbols, at + 4, value);
        put32(symbols, at + 8, 0);
        put16(symbols, at + 12, 0x12);
        put16(symbols, at + 14, 1);
    };
    symbol("Init", 0x01);  // bit 0: Thumb code
    symbol("UnInit", 0x09);
    symbol("EraseSector", 0x11);
    if (withProgramPage) symbol("ProgramPage", 0x19);
    symbol("FlashDevice", 0x44);

    Bytes file(52, 0);
    const auto append = [&](const Bytes& part) {
        const uint32_t at = uint32_t(file.size());
        file.insert(file.end(), part.begin(), part.end());
        file.resize((file.size() + 3) / 4 * 4, 0);
        return at;
    };
    struct Row { const char* name; uint32_t type, address, offset, size, link; };
    const std::vector<Row> rows = {
        {"PrgCode", 1, 0x00, append(code), 64, 0},          {"PrgData", 1, 0x40, append(data), 4, 0},
        {"DevDscr", 1, 0x44, append(device), 4256, 0},      {".symtab", 2, 0, append(symbols), uint32_t(symbols.size()), 5},
        {".strtab", 3, 0, append(names), uint32_t(names.size()), 0}};
    const uint32_t table = uint32_t(file.size());
    file.resize(table + 40 * (rows.size() + 1), 0);
    for (size_t i = 0; i < rows.size(); ++i) {
        const size_t at = table + 40 * (i + 1);
        put32(file, at, nameAt[rows[i].name]);
        put32(file, at + 4, rows[i].type);
        put32(file, at + 12, rows[i].address);
        put32(file, at + 16, rows[i].offset);
        put32(file, at + 20, rows[i].size);
        put32(file, at + 24, rows[i].link);
    }
    put32(file, 0, 0x464C457F);
    file[4] = 1;
    file[5] = 1;
    put16(file, 18, 40);
    put32(file, 32, table);
    put16(file, 46, 40);
    put16(file, 48, uint16_t(rows.size() + 1));
    put16(file, 50, 5);
    return file;
}

constexpr uint32_t kRam = 0x20000000;

// A chip that "executes" the algorithm above: when it is told to run, it looks at PC and does what
// the called function would do. Like real flash, writing can only turn ones into zeros.
class SimulatedChip : public DebugProbe {
public:
    Bytes flash = Bytes(0x40000, 0x00);  // full of old data
    Bytes ram = Bytes(0x10000, 0x55);
    uint32_t registers[17] = {};
    std::vector<uint32_t> erased;
    int pagesWritten = 0;
    bool eraseFails = false;
    bool crashes = false;

    std::string name() const override { return "simulated"; }
    std::string firmware() const override { return "1"; }
    std::optional<double> targetVoltage() override { return 3.3; }
    uint32_t setSpeed(uint32_t khz) override { return khz; }
    void attach() override {}
    void detach() override {}
    void setReset(bool) override {}
    uint32_t readDp(uint8_t) override { return 0; }
    void writeDp(uint8_t, uint32_t) override {}
    uint32_t readAp(uint8_t, uint8_t) override { return 0; }
    void writeAp(uint8_t, uint8_t, uint32_t) override {}
    void writeHalfword(uint32_t, uint16_t) override {}

    void readMemory(uint32_t address, uint32_t* words, size_t count) override {
        for (size_t i = 0; i < count; ++i) words[i] = readOne(address + uint32_t(4 * i));
    }
    void writeMemory(uint32_t address, const uint32_t* words, size_t count) override {
        for (size_t i = 0; i < count; ++i) writeOne(address + uint32_t(4 * i), words[i]);
    }

private:
    uint32_t readOne(uint32_t address) {
        if (address == 0xE000EDF0) return 1u | 1u << 16 | (m_halted ? 1u << 17 : 0u) | 1u << 25;
        if (address == 0xE000EDF8) return m_transfer;
        if (address == 0xE000EDFC) return m_catches;
        const Bytes& memory = address >= kRam ? ram : flash;
        const size_t at = address - (address >= kRam ? kRam : 0x08000000);
        return uint32_t(memory.at(at)) | uint32_t(memory.at(at + 1)) << 8 | uint32_t(memory.at(at + 2)) << 16
               | uint32_t(memory.at(at + 3)) << 24;
    }
    void writeOne(uint32_t address, uint32_t value) {
        if (address == 0xE000EDF8) m_transfer = value;
        else if (address == 0xE000EDFC) m_catches = value;
        else if (address == 0xE000EDF4) {
            if (value >> 16) registers[value & 0x1F] = m_transfer;
            else m_transfer = registers[value & 0x1F];
        } else if (address == 0xE000ED0C) {
            m_halted = (m_catches & 1) != 0;
        } else if (address == 0xE000EDF0) {
            m_halted = (value & 2) != 0;
            if (!m_halted) execute();
        } else if (address >= kRam) {
            for (int i = 0; i < 4; ++i) ram.at(address - kRam + i) = uint8_t(value >> (8 * i));
        } else {
            QFAIL("flash was written directly");
        }
    }
    void execute() {
        const uint32_t function = registers[15] - kRam;
        const uint32_t address = registers[0];
        registers[0] = 0;
        if (function == 0x10) {
            erased.push_back(address);
            if (eraseFails) {
                registers[0] = 1;
            } else {
                const uint32_t offset = address - 0x08000000;
                const uint32_t size = offset < 0x10000 ? 0x4000 : offset < 0x20000 ? 0x10000 : 0x20000;
                std::fill_n(flash.begin() + offset, size, uint8_t(0xFF));
            }
        } else if (function == 0x18) {
            ++pagesWritten;
            for (uint32_t i = 0; i < registers[1]; ++i) {
                flash.at(address - 0x08000000 + i) &= ram.at(registers[2] - kRam + i);
            }
        }
        registers[15] = crashes ? 0xDEAD0000 : (registers[14] & ~1u);
        m_halted = true;
    }

    uint32_t m_transfer = 0;
    uint32_t m_catches = 0;
    bool m_halted = false;
};

Bytes pattern(size_t size, uint8_t seed) {
    Bytes data(size);
    for (size_t i = 0; i < size; ++i) data[i] = uint8_t(seed + i * 7 + (i >> 8));
    return data;
}

ProbeError::Kind errorOf(const std::function<void()>& action) {
    try {
        action();
    } catch (const ProbeError& error) {
        return error.kind();
    }
    return ProbeError::Kind::Usb;  // not expected by any test here
}

}  // namespace

class TestNativeFlash : public QObject {
    Q_OBJECT

private slots:
    void readsAnFlmFile() {
        const FlashAlgorithm a = FlashAlgorithm::fromFlm(makeFlm());
        QCOMPARE(a.name, std::string("Test flash"));
        QCOMPARE(a.flashStart, 0x08000000u);
        QCOMPARE(a.flashSize, 0x40000u);
        QCOMPARE(a.pageSize, 1024u);
        QCOMPARE(int(a.code.size()), 68);
        QCOMPARE(a.code[0x40], uint8_t(0xAA));
        QCOMPARE(a.staticData, 0x40u);
        QCOMPARE(*a.init, 0u);
        QCOMPARE(a.programPage, 0x18u);
        QVERIFY(!a.eraseChip);
        QCOMPARE(int(a.sectors.size()), 6);
        QCOMPARE(a.sectors[4].address, 0x08010000u);
        QCOMPARE(a.sectors[5].size, 0x20000u);
    }

    void refusesDamagedFlmFiles() {
        QVERIFY_EXCEPTION_THROWN(FlashAlgorithm::fromFlm({}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(FlashAlgorithm::fromFlm(Bytes(1000, 0x7F)), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(FlashAlgorithm::fromFlm(makeFlm(false)), std::runtime_error);
        // Cut off anywhere, or with one wrong byte: an error or a result, but never a crash.
        const Bytes good = makeFlm();
        for (size_t i = 0; i < good.size(); i += 5) {
            Bytes cut(good.begin(), good.begin() + long(i));
            QVERIFY_EXCEPTION_THROWN(FlashAlgorithm::fromFlm(cut), std::runtime_error);
            Bytes wrong = good;
            wrong[i] ^= 0xFF;
            try {
                FlashAlgorithm::fromFlm(wrong);
            } catch (const std::runtime_error&) {
            }
        }
    }

    void findsTheSectorsOfARange() {
        const FlashAlgorithm a = FlashAlgorithm::fromFlm(makeFlm());
        QCOMPARE(int(a.sectorsIn(0x08000000, 1).size()), 1);
        QCOMPARE(int(a.sectorsIn(0x08003FFF, 2).size()), 2);
        QCOMPARE(int(a.sectorsIn(0x08004000, 0x4000).size()), 1);
        QCOMPARE(int(a.sectorsIn(0x08000000, 0x40000).size()), 6);
    }

    void canBeRestrictedToTheRealFlash() {
        FlashAlgorithm a = FlashAlgorithm::fromFlm(makeFlm());
        a.restrictTo(0x08000000, 0x20000);
        QCOMPARE(int(a.sectors.size()), 5);
        QCOMPARE(a.flashSize, 0x20000u);
        QVERIFY_EXCEPTION_THROWN(a.restrictTo(0x20000000, 0x1000), std::runtime_error);

        SimulatedChip chip;
        ArmTarget target(chip);
        FlashAlgorithm small = FlashAlgorithm::fromFlm(makeFlm());
        small.restrictTo(0x08000000, 0x20000);
        FlashProgrammer programmer(target, small, {kRam, 0x10000});
        programmer.eraseAll();
        QCOMPARE(int(chip.erased.size()), 5);
        QCOMPARE(errorOf([&] { programmer.program({{0x0801FFFF, pattern(2, 1)}}); }), ProbeError::Kind::Unsupported);
    }

    void programsOverOldDataAndVerifies() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 0x10000});
        // An odd start and an odd length, and a second piece in another sector.
        const std::vector<FirmwareSegment> firmware{{0x08000000, pattern(5001, 1)}, {0x08010123, pattern(777, 9)}};
        programmer.program(firmware);
        QCOMPARE(chip.erased, (std::vector<uint32_t>{0x08000000, 0x08010000}));
        programmer.verify(firmware);
        QVERIFY(std::equal(firmware[0].data.begin(), firmware[0].data.end(), chip.flash.begin()));
        QCOMPARE(chip.flash[5001], uint8_t(0xFF));   // rest of the erased sector
        QCOMPARE(chip.flash[0x4000], uint8_t(0x00));  // a sector that was not touched
    }

    void worksWithRamForOnlyOneBuffer() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 2560});
        const std::vector<FirmwareSegment> firmware{{0x08000000, pattern(9000, 3)}};
        programmer.program(firmware);
        programmer.verify(firmware);
        QCOMPARE(errorOf([&] { FlashProgrammer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 1536}); }),
                 ProbeError::Kind::Unsupported);
    }

    void leavesOutEmptyPages() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 0x10000});
        Bytes data(10 * 1024, 0xFF);
        data[0] = 1;
        data[9 * 1024] = 2;
        programmer.program({{0x08000000, data}});
        QCOMPARE(chip.pagesWritten, 2);
        programmer.verify({{0x08000000, data}});
    }

    void verifyNamesTheFirstDifference() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 0x10000});
        const std::vector<FirmwareSegment> firmware{{0x08000001, pattern(20000, 5)}};
        programmer.program(firmware);
        chip.flash[17000] ^= 0x10;
        try {
            programmer.verify(firmware);
            QFAIL("the difference was not found");
        } catch (const ProbeError& error) {
            QCOMPARE(error.kind(), ProbeError::Kind::Mismatch);
            QVERIFY(std::string(error.what()).find("0x08004268") != std::string::npos);
        }
    }

    void nothingIsErasedWhenTheFirmwareDoesNotFit() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 0x10000});
        const std::vector<FirmwareSegment> firmware{{0x08000000, pattern(100, 1)}, {0x0803FFFF, pattern(2, 1)}};
        QCOMPARE(errorOf([&] { programmer.program(firmware); }), ProbeError::Kind::Unsupported);
        QVERIFY(chip.erased.empty());
    }

    void reportsErrorsOfTheAlgorithm() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 0x10000});
        chip.eraseFails = true;
        QCOMPARE(errorOf([&] { programmer.eraseAll(); }), ProbeError::Kind::Flash);
        chip.crashes = true;
        QCOMPARE(errorOf([&] { programmer.eraseAll(); }), ProbeError::Kind::Flash);
    }

    void progressReachesTheTotalAndCanCancel() {
        SimulatedChip chip;
        ArmTarget target(chip);
        FlashProgrammer programmer(target, FlashAlgorithm::fromFlm(makeFlm()), {kRam, 0x10000});
        uint64_t last = 0, total = 0;
        programmer.setProgress([&](FlashStep, uint64_t d, uint64_t t) { last = d; total = t; return true; });
        programmer.eraseAll();
        QCOMPARE(total, uint64_t(0x40000));
        QCOMPARE(last, total);
        chip.erased.clear();
        programmer.setProgress([&](FlashStep, uint64_t d, uint64_t) { return d == 0; });
        QCOMPARE(errorOf([&] { programmer.eraseAll(); }), ProbeError::Kind::Cancelled);
        QCOMPARE(int(chip.erased.size()), 1);
    }
};

QTEST_GUILESS_MAIN(TestNativeFlash)
#include "tst_nativeflash.moc"
