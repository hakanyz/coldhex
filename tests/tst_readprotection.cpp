#include <QtTest>
#include "native/ReadProtection.h"
#include <map>

using namespace native;

namespace {

// The flash controller of a chip family, as far as the read-out protection uses it: it wants its
// keys in the right order, erases the flash when the protection goes away, and notes any attempt
// to write level 2, which would destroy a real chip.
class FakeController : public DebugProbe {
public:
    enum class Family { F1, Artery, F4, L4, L5, H7, L0 };

    explicit FakeController(Family family, uint32_t rdp) : m_family(family) {
        switch (family) {
        case Family::F1:
        case Family::Artery:
            base = 0x40022000;
            for (uint32_t i = 0; i < 24; ++i) option[i] = 0xFFFF;
            option[0] = rdp == 0xFF ? 0xFFFF : uint16_t(rdp | (~rdp & 0xFF) << 8);
            option[1] = 0x12ED;  // the user's own settings
            option[4] = 0x00FF;  // write protection
            loaded = option[0];
            control = 0x80;
            break;
        case Family::F4: base = 0x40023C00; word = 0x0FFF00EC | rdp << 8; break;  // without the lock bit
        case Family::L4: base = 0x40022000; word = 0xFFEFF800 | rdp; control = 0xC0000000; break;
        case Family::L5: base = 0x40022000; word = 0x7FEFF800 | rdp; control = 0xC0000000; break;
        case Family::H7: base = 0x52002000; word = 0x1BC600F0 | rdp << 8; next = word; control = 1; break;
        case Family::L0: base = 0x40022000; word = 0x00800000 | rdp; control = 5; break;
        }
    }

    bool flashErased = false;
    bool wroteLevel2 = false;
    bool acceptsKeys = true;
    uint32_t base = 0;
    uint32_t word = 0;  // the register with the RDP byte
    std::map<uint32_t, uint16_t> option;
    uint16_t loaded = 0;  // the RDP value the chip works with: read from the option bytes at power-on

    void powerCycle() {
        if (!option.empty()) loaded = option[0];
    }

    std::string name() const override { return "fake"; }
    std::string firmware() const override { return "1"; }
    std::optional<double> targetVoltage() override { return {}; }
    uint32_t setSpeed(uint32_t khz) override { return khz; }
    void attach() override {}
    void detach() override {}
    void setReset(bool) override {}
    uint32_t readDp(uint8_t) override { return 0; }
    void writeDp(uint8_t, uint32_t) override {}
    uint32_t readAp(uint8_t, uint8_t) override { return 0; }
    void writeAp(uint8_t, uint8_t, uint32_t) override {}

    void readMemory(uint32_t address, uint32_t* words, size_t count) override {
        for (size_t i = 0; i < count; ++i) words[i] = read(address + uint32_t(4 * i));
    }
    void writeMemory(uint32_t address, const uint32_t* words, size_t count) override {
        for (size_t i = 0; i < count; ++i) write(address + uint32_t(4 * i), words[i]);
    }
    void writeHalfword(uint32_t address, uint16_t value) override {
        const uint32_t index = (address - 0x1FFFF800) / 2;
        if (index == 0 && (value & 0xFF) == 0xCC) wroteLevel2 = true;
        if (!(control & 1u << 9) || !(control & 1u << 4)) return;  // not unlocked, or not programming
        option[index] &= value;
        const bool wasLocked = (loaded & 0xFF) != 0xA5 && (loaded & 0xFF) != 0xAA;
        const bool opens = index == 0 && ((value & 0xFF) == 0xA5 || (value & 0xFF) == 0xAA);
        if (wasLocked && opens) flashErased = true;
    }

private:
    bool keysOk(int& state, uint32_t value, uint32_t first, uint32_t second) {
        if (acceptsKeys && state == 0 && value == first) state = 1;
        else if (state == 1 && value == second) state = 2;
        else state = -1;
        return state == 2;
    }
    void apply(uint32_t value, int shift) {
        const uint32_t rdp = (value >> shift) & 0xFF;
        if (rdp == 0xCC) wroteLevel2 = true;
        if (((word >> shift) & 0xFF) != 0xAA && rdp == 0xAA) flashErased = true;
        word = value;
    }
    uint32_t read(uint32_t address) const {
        if (address >= 0x1FFFF800 && address < 0x1FFFF830) {
            const uint32_t i = (address - 0x1FFFF800) / 2;
            return option.at(i) | uint32_t(option.at(i + 1)) << 16;
        }
        const uint32_t reg = address - base;
        switch (m_family) {
        case Family::F1:
        case Family::Artery:
            if (reg == 0x10) return control;
            if (reg == 0x1C) return (loaded & 0xFF) != 0xA5 && (loaded & 0xFF) != 0xAA ? 2 : 0;
            return 0;
        case Family::F4: return reg == 0x14 ? word | (m_optionState == 2 ? 0 : 1) : 0;
        case Family::L4: return reg == 0x20 ? word : reg == 0x14 ? control : 0;
        case Family::L5: return reg == 0x40 ? word : reg == 0x28 ? control : 0;
        case Family::H7: return reg == 0x18 ? control : reg == 0x1C ? word & ~1u : reg == 0x20 ? next : 0;
        case Family::L0: return reg == 0x04 ? control : reg == 0x1C ? word : 0;
        }
        return 0;
    }
    void write(uint32_t address, uint32_t value) {
        const uint32_t reg = address - base;
        const bool l5 = m_family == Family::L5;
        switch (m_family) {
        case Family::F1:
        case Family::Artery:
            if (reg == 0x04) keysOk(m_flashState, value, 0x45670123, 0xCDEF89AB);
            if (reg == 0x08 && keysOk(m_optionState, value, 0x45670123, 0xCDEF89AB) && m_flashState == 2) control = 1u << 9;
            if (reg == 0x10) {
                control = (control & 1u << 9) | (value & ~(1u << 9));
                if ((control & 1u << 9) && (value & 0x60) == 0x60) {
                    for (auto& entry : option) entry.second = 0xFFFF;
                }
            }
            break;
        case Family::F4:
            if (reg == 0x08) keysOk(m_optionState, value, 0x08192A3B, 0x4C5D6E7F);
            if (reg == 0x14 && m_optionState == 2 && (value & 2)) apply(value & ~3u, 8);
            break;
        case Family::L4:
        case Family::L5:
            if (reg == 0x08 && keysOk(m_flashState, value, 0x45670123, 0xCDEF89AB)) control &= ~(1u << 31);
            if (reg == (l5 ? 0x10u : 0x0Cu) && keysOk(m_optionState, value, 0x08192A3B, 0x4C5D6E7F)) control &= ~(1u << 30);
            if (reg == (l5 ? 0x40u : 0x20u) && !(control >> 30)) next = value;
            if (reg == (l5 ? 0x28u : 0x14u)) {
                if ((value & 1u << 17) && !(control >> 30)) apply(next, 0);
                control = value & 0xC0000000;
            }
            break;
        case Family::H7:
            if (reg == 0x08 && keysOk(m_optionState, value, 0x08192A3B, 0x4C5D6E7F)) control = 0;
            if (reg == 0x20 && control == 0) next = value;
            if (reg == 0x18) {
                if ((value & 2) && control == 0) apply(next, 8);
                control = value & 1;
            }
            break;
        case Family::L0:
            if (reg == 0x0C && keysOk(m_flashState, value, 0x89ABCDEF, 0x02030405)) control &= ~1u;
            if (reg == 0x14 && m_flashState == 2 && keysOk(m_optionState, value, 0xFBEAD9C8, 0x24252627)) control &= ~4u;
            if (address == 0x1FF80000 && control == 0 && uint16_t(value) == uint16_t(~(value >> 16))) {
                apply((word & ~0xFFu) | (value & 0xFF), 0);
            }
            break;
        }
    }

    Family m_family;
    uint32_t control = 0;
    uint32_t next = 0;
    int m_flashState = 0;
    int m_optionState = 0;
};

}  // namespace

Q_DECLARE_METATYPE(FakeController::Family)

// A Nordic chip, whose control access ports erase it, or a Microchip SAM with its device service unit.
class FakeEraseUnit : public FakeController {
public:
    FakeEraseUnit() : FakeController(Family::F4, 0x55) {}
    bool locked = true;
    bool eraseForbidden = false;
    std::vector<int> erased;  // the ports that were used, -1 for the unit of a SAM
    bool pinPulled = false;
    uint32_t busyValue = 1, doneValue = 0;

    uint32_t readAp(uint8_t port, uint8_t address) override {
        if (port == 0) return locked ? 0 : 1u << 6;  // CSW of the core
        if (address == 0x0C) return locked ? 0 : 1;
        if (address == 0x08) return m_busy-- > 0 ? busyValue : doneValue;
        return 0;
    }
    void writeAp(uint8_t port, uint8_t address, uint32_t value) override {
        if (address == 0x04 && value == 1) { erased.push_back(port); m_busy = 3; }
        if (address == 0x00 && value == 0 && !erased.empty()) locked = false;
    }
    void readMemory(uint32_t address, uint32_t* words, size_t) override {
        const bool done = address == 0x41002100 && !erased.empty() && m_busy-- <= 0;
        *words = (locked ? 1u << 16 : 0) | (eraseForbidden ? 1u << 21 : 0) | (done ? 1u << 8 : 0);
    }
    void writeMemory(uint32_t address, const uint32_t* words, size_t) override {
        if (address == 0x41002100 && (*words & 0x10)) { erased.push_back(-1); m_busy = 3; }
    }
    void setReset(bool asserted) override {
        if (asserted) pinPulled = true;
        else if (!erased.empty()) locked = false;
    }

private:
    int m_busy = 0;
};

class TestReadProtection : public QObject {
    Q_OBJECT

private:
    static void families() {
        QTest::addColumn<QByteArray>("chip");
        QTest::addColumn<int>("family");
        QTest::addColumn<uint>("open");
        const auto row = [](const char* chip, FakeController::Family family, uint open) {
            QTest::newRow(chip) << QByteArray(chip) << int(family) << open;
        };
        row("STM32F103C8", FakeController::Family::F1, 0xA5);
        row("GD32F303CC", FakeController::Family::F1, 0xA5);
        row("STM32F051R8", FakeController::Family::F1, 0xAA);  // the other key: 0xA5 would keep it locked
        row("AT32F403ACGU7", FakeController::Family::Artery, 0xA5);
        row("STM32F407VE", FakeController::Family::F4, 0xAA);
        row("GD32F470ZG", FakeController::Family::F4, 0xAA);
        row("STM32L476RG", FakeController::Family::L4, 0xAA);
        row("STM32L552ZETxQ", FakeController::Family::L5, 0xAA);
        row("STM32H743ZITx", FakeController::Family::H7, 0xAA);
        row("STM32L073RZ", FakeController::Family::L0, 0xAA);
    }

private slots:
    void lockKeepsTheFlash_data() { families(); }
    void lockKeepsTheFlash() {
        QFETCH(QByteArray, chip);
        QFETCH(int, family);
        QFETCH(uint, open);
        const auto method = ReadProtection::forChip(chip.toStdString());
        QVERIFY(method);
        FakeController probe(FakeController::Family(family), open);
        QCOMPARE(method->level(probe), 0);
        const uint32_t before = probe.word;
        QVERIFY(!method->isLocked(probe));
        QVERIFY(method->lock(probe));
        QVERIFY(method->isLocked(probe));  // also on chips that show it only after the next power-on
        probe.powerCycle();
        QVERIFY(method->isLocked(probe));
        QCOMPARE(method->level(probe), 1);
        QVERIFY(!probe.flashErased);
        QVERIFY(!probe.wroteLevel2);
        // The user's other settings are as they were.
        if (!probe.option.empty()) {
            QCOMPARE(probe.option[1], uint16_t(0x12ED));
            QCOMPARE(probe.option[4], uint16_t(0x00FF));
        } else {
            const bool second = family == int(FakeController::Family::F4) || family == int(FakeController::Family::H7);
            const uint32_t rdpBits = second ? 0xFF00u : 0xFFu;
            QCOMPARE(probe.word & ~rdpBits & ~3u, before & ~rdpBits & ~3u);
        }
        QVERIFY(!method->lock(probe));  // nothing left to do
    }

    void lockingTwiceWithoutAPowerCycleChangesNothing() {
        const auto method = ReadProtection::forChip("STM32F051R8");
        FakeController probe(FakeController::Family::F1, 0xAA);
        QVERIFY(method->lock(probe));
        const auto before = probe.option;
        QVERIFY(!method->lock(probe));
        QVERIFY(probe.option == before);
        QVERIFY(method->isLocked(probe));
    }

    void unlockErasesTheFlash_data() { families(); }
    void unlockErasesTheFlash() {
        QFETCH(QByteArray, chip);
        QFETCH(int, family);
        const auto method = ReadProtection::forChip(chip.toStdString());
        FakeController probe(FakeController::Family(family), 0xFF);  // any odd value is level 1
        QCOMPARE(method->level(probe), 1);
        QVERIFY(method->unlock(probe));
        QVERIFY(probe.flashErased);
        QVERIFY(!probe.wroteLevel2);
        probe.powerCycle();
        QCOMPARE(method->level(probe), 0);
        QFETCH(uint, open);
        if (!probe.option.empty()) QCOMPARE(uint(probe.option[0] & 0xFF), open);
        QVERIFY(!method->unlock(probe));
    }

    void aPermanentlyLockedChipIsLeftAlone() {
        const auto method = ReadProtection::forChip("STM32F407VE");
        FakeController probe(FakeController::Family::F4, 0xCC);
        QCOMPARE(method->level(probe), 2);
        const uint32_t before = probe.word;
        try {
            method->unlock(probe);
            QFAIL("no error");
        } catch (const ProbeError& error) {
            QCOMPARE(error.kind(), ProbeError::Kind::Protected);
        }
        QVERIFY(!method->lock(probe));
        QCOMPARE(probe.word, before);
    }

    void aChipThatRefusesTheKeysIsReported_data() { families(); }
    void aChipThatRefusesTheKeysIsReported() {
        QFETCH(QByteArray, chip);
        QFETCH(int, family);
        const auto method = ReadProtection::forChip(chip.toStdString());
        FakeController probe(FakeController::Family(family), 0xFF);
        probe.acceptsKeys = false;
        QVERIFY_EXCEPTION_THROWN(method->unlock(probe), ProbeError);
        QVERIFY(!probe.flashErased);
        QCOMPARE(method->level(probe), 1);
    }

    void chipsThatHideTheirCoreAreErasedFromOutside_data() {
        QTest::addColumn<QString>("chip");
        QTest::addColumn<QList<int>>("ports");
        QTest::newRow("nRF52") << "nRF52840_xxAA" << QList<int>{1};
        QTest::newRow("nRF53") << "nRF5340_xxAA" << QList<int>{3, 2};  // both cores
        QTest::newRow("nRF91") << "nRF9160_xxAA" << QList<int>{4};
        QTest::newRow("nRF54L") << "nRF54L15" << QList<int>{2};
        QTest::newRow("SAM D21") << "ATSAMD21G18A" << QList<int>{-1};
    }
    void chipsThatHideTheirCoreAreErasedFromOutside() {
        QFETCH(QString, chip);
        QFETCH(QList<int>, ports);
        const auto method = ReadProtection::forChip(chip.toStdString());
        QVERIFY(method && method->worksWithoutCore() && !method->canLock());
        FakeEraseUnit probe;
        if (chip.startsWith("nRF54")) {
            probe.busyValue = 2;
            probe.doneValue = 1;
        }
        const auto used = [&]() { return QList<int>(probe.erased.begin(), probe.erased.end()); };
        QCOMPARE(method->level(probe), 1);
        QVERIFY(method->unlock(probe));
        QCOMPARE(used(), ports);
        QCOMPARE(method->level(probe), 0);
        QCOMPARE(probe.pinPulled, chip.startsWith("ATSAM"));
        QVERIFY(!method->unlock(probe));  // open already: nothing is erased a second time
        QCOMPARE(used(), ports);
        QVERIFY_EXCEPTION_THROWN(method->lock(probe), ProbeError);
    }

    void aSamThatForbidsErasingIsLeftAlone() {
        FakeEraseUnit probe;
        probe.eraseForbidden = true;
        QVERIFY_EXCEPTION_THROWN(ReadProtection::forChip("ATSAME54P20A")->unlock(probe), ProbeError);
        QVERIFY(probe.erased.empty());
    }

    void trustZoneIsHandledOnStm32L5() {
        const auto method = ReadProtection::forChip("STM32L552ZE");
        FakeController probe(FakeController::Family::L5, 0xAA);
        probe.word |= 1u << 31;
        QVERIFY_EXCEPTION_THROWN(method->lock(probe), ProbeError);
        QVERIFY(method->unlock(probe));  // switches TrustZone off
        QCOMPARE(probe.word >> 31, 0u);
    }

    void unknownFamiliesHaveNoRecipe() {
        for (const char* chip : {"STM32H7R7I8", "STM32U575ZI", "STM32H563ZI", "STM32WB05KZ", "PY32F002B", "MSPM0G3507", "nRF51822_xxAA",
                                 "ATSAM4S16C", "RP2040", ""}) {
            QVERIFY2(!ReadProtection::forChip(chip), chip);
        }
        for (const char* chip : {"stm32f407vg", "APM32F103CB", "APM32F407VG", "GD32F450ZK", "STM32WB55CC", "STM32L152RE",
                                 "AT32F437ZMT7", "PY32F030F16U6TR", "STM32G071RB", "STM32F746ZG"}) {
            QVERIFY2(ReadProtection::forChip(chip), chip);
        }
    }
};

QTEST_GUILESS_MAIN(TestReadProtection)
#include "tst_readprotection.moc"
