#include <QtTest>
#include "native/ArmTarget.h"
#include "native/CmsisDapProbe.h"
#include "native/StLinkProbe.h"
#include <deque>
#include <functional>
#include <map>

using namespace native;
using Bytes = std::vector<uint8_t>;

namespace {

// A USB probe made of a function: gets what the driver sends, returns the answer (may be empty).
class ScriptedPipe : public UsbPipe {
public:
    using Handler = std::function<Bytes(const Bytes&)>;
    explicit ScriptedPipe(Handler handler) : m_handler(std::move(handler)) {}
    void write(const uint8_t* data, size_t size) override {
        const Bytes answer = m_handler(Bytes(data, data + size));
        if (!answer.empty()) m_answers.push_back(answer);
    }
    size_t read(uint8_t* data, size_t size) override {
        if (m_answers.empty()) throw ProbeError(ProbeError::Kind::Usb, "timeout");
        const Bytes answer = m_answers.front();
        m_answers.pop_front();
        // Like real USB: after a full packet the host waits for more, unless its buffer is full.
        if (size > answer.size() && answer.size() % 64 == 0) throw ProbeError(ProbeError::Kind::Usb, "timeout");
        const size_t count = std::min(size, answer.size());
        std::copy_n(answer.begin(), count, data);
        return count;
    }

private:
    Handler m_handler;
    std::deque<Bytes> m_answers;
};

// A Cortex-M4 whose debug registers behave like the real ones as far as ArmTarget uses them.
class FakeChipProbe : public DebugProbe {
public:
    bool pinWired = true;
    bool failAttach = false;
    bool pinLow = false;
    bool debugOn = false;
    bool halted = false;
    bool resetSeen = false;
    uint32_t demcr = 0;
    int restarts = 0;

    std::string name() const override { return "fake"; }
    std::string firmware() const override { return "1"; }
    std::optional<double> targetVoltage() override { return 3.3; }
    uint32_t setSpeed(uint32_t khz) override { return khz; }
    void attach() override {
        if (failAttach) throw ProbeError(ProbeError::Kind::NoTarget, "no chip");
    }
    void detach() override {}
    void setReset(bool asserted) override {
        if (pinWired && pinLow && !asserted) restart();
        pinLow = asserted;
    }
    uint32_t readDp(uint8_t) override { return 0x2BA01477; }
    void writeDp(uint8_t, uint32_t) override {}
    uint32_t readAp(uint8_t, uint8_t) override { return 0; }
    void writeAp(uint8_t, uint8_t, uint32_t) override {}
    void writeHalfword(uint32_t, uint16_t) override {}
    void readMemory(uint32_t address, uint32_t* words, size_t) override {
        if (address == 0xE000ED00) *words = 0x410FC241;
        else if (address == 0xE000EDFC) *words = demcr;
        else if (address == 0xE000EDF0) {
            if (pinWired && pinLow) resetSeen = true;
            *words = (debugOn ? 1u : 0u) | (halted ? 1u << 17 : 0u) | (resetSeen ? 1u << 25 : 0u);
            resetSeen = false;
        } else *words = 0;
    }
    void writeMemory(uint32_t address, const uint32_t* words, size_t) override {
        if (address == 0xE000EDFC) demcr = *words;
        if (address == 0xE000EDF0 && (*words >> 16) == 0xA05F) {
            debugOn = (*words & 1) != 0;
            halted = debugOn && (*words & 2) != 0;
        }
        if (address == 0xE000ED0C && *words == 0x05FA0004) restart();
    }

private:
    void restart() {
        ++restarts;
        resetSeen = true;
        halted = debugOn && (demcr & 1) != 0;  // the catch needs debugging switched on
    }
};

}  // namespace

class TestNativeProbe : public QObject {
    Q_OBJECT

private:
    // An ST-Link V2J37 for everything the driver asks at the start; `next` handles the rest.
    static std::unique_ptr<UsbPipe> stLink(ScriptedPipe::Handler next, uint8_t version0 = 0x29, uint8_t version1 = 0x40) {
        return std::make_unique<ScriptedPipe>([=](const Bytes& c) -> Bytes {
            if (c[0] == 0xF1) return {version0, version1, 0x83, 0x04, 0x48, 0x37};
            if (c[0] == 0xF5) return {1, 0};
            if (c[0] == 0xF2 && c[1] == 0x4B) return {0x80, 0};
            return next(c);
        });
    }

private slots:
    void stLinkReportsFirmwareAndVoltage() {
        StLinkProbe probe(stLink([](const Bytes& c) -> Bytes {
            return c[0] == 0xF7 ? Bytes{0xD0, 0x07, 0, 0, 0xBE, 0x0A, 0, 0} : Bytes{};  // 2000 and 2750
        }));
        QCOMPARE(probe.firmware(), std::string("V2J37"));
        QVERIFY(qAbs(*probe.targetVoltage() - 3.3) < 0.001);
    }

    void stLinkRefusesOldFirmware() {
        // 0x25 0xC0 = V2J23
        QVERIFY_EXCEPTION_THROWN(StLinkProbe(stLink([](const Bytes&) { return Bytes{}; }, 0x25, 0xC0)), ProbeError);
    }

    void stLinkSplitsReadsAtAddressBlocks() {
        std::vector<std::pair<uint32_t, uint32_t>> reads;
        StLinkProbe probe(stLink([&](const Bytes& c) -> Bytes {
            if (c[1] == 0x07) {
                const uint32_t address = c[2] | c[3] << 8 | c[4] << 16 | uint32_t(c[5]) << 24;
                const uint32_t size = c[6] | c[7] << 8;
                reads.push_back({address, size});
                Bytes data(size, 0);
                for (size_t i = 0; i < size; i += 4) data[i] = uint8_t((address + i) >> 2);
                return data;
            }
            if (c[1] == 0x3E) return Bytes(12, 0x80);
            return {};
        }));
        std::vector<uint32_t> words(300);
        probe.readMemory(0x200003F8, words.data(), words.size());
        QCOMPARE(int(reads.size()), 3);
        QCOMPARE(reads[0].first, 0x200003F8u);
        QCOMPARE(reads[0].second, 8u);
        QCOMPARE(reads[1].first, 0x20000400u);
        QCOMPARE(reads[1].second, 1024u);
        QCOMPARE(reads[2].second, 1200u - 8u - 1024u);
        QCOMPARE(words[2], uint32_t(uint8_t(0x20000400 >> 2)));
    }

    void stLinkTellsMissingChipApartFromRefusedAccess() {
        QCOMPARE(StLinkProbe::statusError(0x09).kind(), ProbeError::Kind::NoTarget);
        QCOMPARE(StLinkProbe::statusError(0x11).kind(), ProbeError::Kind::Fault);
        QCOMPARE(StLinkProbe::statusError(0x10).kind(), ProbeError::Kind::Wait);
    }

    void cmsisDapReadsMemoryInPackets_data() {
        QTest::addColumn<int>("packetSize");
        QTest::newRow("full speed") << 64;
        QTest::newRow("large packets") << 512;
    }

    void cmsisDapReadsMemoryInPackets() {
        QFETCH(int, packetSize);
        uint32_t tar = 0;
        CmsisDapProbe probe(std::make_unique<ScriptedPipe>([&](const Bytes& c) -> Bytes {
            switch (c[0]) {
            case 0x00: return c[1] == 0xFF ? Bytes{0, 2, uint8_t(packetSize), uint8_t(packetSize >> 8)} : Bytes{0, 0};
            case 0x05:
            {
                Bytes answer{5, c[2], 1};
                size_t at = 3;
                for (int i = 0; i < c[2]; ++i) {
                    const uint8_t request = c[at++];
                    if (request & 0x02) {
                        for (int b = 0; b < 4; ++b) answer.push_back(uint8_t(tar >> (8 * b)));
                        if (request == 0x0F) tar += 4;  // AP read, DRW
                        continue;
                    }
                    if (request == 0x05) tar = c[at] | c[at + 1] << 8 | c[at + 2] << 16 | uint32_t(c[at + 3]) << 24;
                    at += 4;
                }
                return answer;
            }
            case 0x06: {
                Bytes answer{6, c[2], c[3], 1};
                for (int i = 0; i < c[2]; ++i) {
                    for (int b = 0; b < 4; ++b) answer.push_back(uint8_t(tar >> (8 * b)));
                    tar += 4;
                }
                return answer;
            }
            default: return Bytes{c[0], 0};
            }
        }), "fake");
        std::vector<uint32_t> words(46);  // more than one packet of 64 bytes
        probe.readMemory(0x08000000, words.data(), words.size());
        for (size_t i = 0; i < words.size(); ++i) QCOMPARE(words[i], uint32_t(0x08000000 + 4 * i));

        std::vector<uint32_t> exact(31);  // an answer of 4 + 31 * 4 = 128 bytes with large packets
        probe.readMemory(0x08000000, exact.data(), exact.size());
        QCOMPARE(exact.back(), uint32_t(0x08000000 + 4 * 30));

        std::vector<uint32_t> few(5);  // short reads go out as single accesses in one message
        probe.readMemory(0x080003F8, few.data(), few.size());
        for (size_t i = 0; i < few.size(); ++i) QCOMPARE(few[i], uint32_t(0x080003F8 + 4 * i));

        std::vector<DebugProbe::WordAccess> scattered;  // reads and writes mixed, several messages
        for (uint32_t i = 0; i < 12; ++i) scattered.push_back({0x20000000 + 0x100 * i, i % 3 == 0, 7});
        const std::vector<uint32_t> values = probe.accessWords(scattered);
        QCOMPARE(int(values.size()), 8);
        QCOMPARE(values.front(), 0x20000100u);
        QCOMPARE(values.back(), 0x20000B00u);
    }

    void cmsisDapClearsTheErrorAfterARefusedAccess() {
        bool cleared = false;
        CmsisDapProbe probe(std::make_unique<ScriptedPipe>([&](const Bytes& c) -> Bytes {
            if (c[0] == 0x00) return {0, 0};
            if (c[0] == 0x05 && c[3] == 0x00) cleared = c[4] == 0x1E;  // DP write, ABORT
            // The chip refuses what is read through its memory port: answer FAULT.
            if (c[0] == 0x05 && c.back() == 0x0F) return {5, uint8_t(c[2] - 1), 4};
            if (c[0] == 0x06) return {6, 0, 0, 4};
            return {c[0], 1, 1};
        }), "fake");
        for (size_t count : {1, 12}) {  // a short and a long read take different ways
            cleared = false;
            std::vector<uint32_t> words(count);
            try {
                probe.readMemory(0xF0000000, words.data(), count);
                QFAIL("no error");
            } catch (const ProbeError& error) {
                QCOMPARE(error.kind(), ProbeError::Kind::Fault);
            }
            QVERIFY(cleared);
        }
    }

    void normalConnectDoesNotDisturbTheProgram() {
        FakeChipProbe probe;
        ArmTarget target(probe);
        const ConnectReport report = target.connect(ConnectMode::Normal);
        QCOMPARE(report.core, std::string("Cortex-M4 r0p1"));
        QVERIFY(!report.halted);
        QCOMPARE(probe.restarts, 0);
    }

    void connectUnderResetStopsAFreshChip() {
        FakeChipProbe probe;  // debugging is off, as after power-on
        ArmTarget target(probe);
        const ConnectReport report = target.connect(ConnectMode::UnderReset);
        QVERIFY(report.halted);
        QVERIFY(report.resetPinWorks);
        QCOMPARE(probe.restarts, 1);
        QVERIFY(!probe.pinLow);
        QCOMPARE(probe.demcr & 1, 0u);
    }

    void connectUnderResetWorksWithoutTheResetPin() {
        FakeChipProbe probe;
        probe.pinWired = false;
        ArmTarget target(probe);
        const ConnectReport report = target.connect(ConnectMode::UnderReset);
        QVERIFY(report.halted);
        QVERIFY(!report.resetPinWorks);
        QCOMPARE(probe.restarts, 1);
    }

    void failedConnectReleasesTheResetPin() {
        FakeChipProbe probe;
        probe.failAttach = true;
        ArmTarget target(probe);
        QVERIFY_EXCEPTION_THROWN(target.connect(ConnectMode::UnderReset), ProbeError);
        QVERIFY(!probe.pinLow);
    }

    void disconnectLetsTheProgramRun() {
        FakeChipProbe probe;
        ArmTarget target(probe);
        target.connect(ConnectMode::UnderReset);
        target.disconnect();
        QVERIFY(!probe.halted);
        QVERIFY(!probe.debugOn);
    }

    void resetRestartsAndResetAndHaltStops() {
        FakeChipProbe probe;
        ArmTarget target(probe);
        target.connect(ConnectMode::Normal);
        target.resetAndHalt();
        QVERIFY(target.isHalted());
        target.reset();
        QVERIFY(!target.isHalted());
        QCOMPARE(probe.restarts, 2);
    }
};

QTEST_GUILESS_MAIN(TestNativeProbe)
#include "tst_nativeprobe.moc"
