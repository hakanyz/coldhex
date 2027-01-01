#include <QtTest>
#include "native/ArmTarget.h"
#include "native/CmsisDapProbe.h"
#include "native/LinuxProbes.h"
#include "native/StLinkProbe.h"
#include <deque>
#include <functional>
#include <map>
#include <set>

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

// Like CMSIS-DAP v1 over HID: every message is filled up to one report, longer ones do not fit.
class ReportPipe : public ScriptedPipe {
public:
    ReportPipe(Handler handler, size_t report)
        : ScriptedPipe([handler, report](const Bytes& request) {
              if (request.size() > report) throw ProbeError(ProbeError::Kind::Usb, "too long");
              Bytes padded = request;
              padded.resize(report, 0);
              Bytes answer = handler(padded);
              answer.resize(report, 0xEE);
              return answer;
          }), m_report(report) {}
    size_t largestMessage() const override { return m_report; }

private:
    size_t m_report;
};

// The files of /sys, as far as the search for probes looks at them.
class FakeFiles : public FileTree {
public:
    std::map<std::string, std::string> files;

    std::vector<std::string> list(const std::string& folder) const override {
        std::set<std::string> names;
        for (const auto& file : files) {
            if (file.first.rfind(folder + "/", 0) != 0) continue;
            const std::string rest = file.first.substr(folder.size() + 1);
            names.insert(rest.substr(0, rest.find('/')));
        }
        return {names.begin(), names.end()};
    }
    std::string read(const std::string& file) const override {
        const auto found = files.find(file);
        return found == files.end() ? std::string() : found->second;
    }

    void addDevice(const std::string& name, const char* vendor, const char* product, const char* text, const Bytes& descriptors) {
        const std::string folder = "/usb/" + name + "/";
        files[folder + "idVendor"] = std::string(vendor) + "\n";
        files[folder + "idProduct"] = std::string(product) + "\n";
        files[folder + "product"] = std::string(text) + "\n";
        files[folder + "serial"] = "S" + name + "\n";
        files[folder + "busnum"] = "1\n";
        files[folder + "devnum"] = "12\n";
        files[folder + "bConfigurationValue"] = "1\n";
        files[folder + "descriptors"] = std::string(descriptors.begin(), descriptors.end());
        files["/usb/" + name + ":1.0/bInterfaceNumber"] = "00\n";
    }
};

Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
Bytes deviceAndConfiguration() { return Bytes{18, 1, 0, 2, 0, 0, 0, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1} + Bytes{9, 2, 0, 0, 1, 1, 0, 0, 0}; }
Bytes interface_(uint8_t number, uint8_t setting, uint8_t type) { return {9, 4, number, setting, 0, type, 0, 0, 0}; }
Bytes endpoint(uint8_t address, uint8_t type, uint16_t size) { return {7, 5, address, type, uint8_t(size), uint8_t(size >> 8), 0}; }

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
        QTest::addColumn<int>("report");  // 0 = CMSIS-DAP v2
        QTest::newRow("full speed") << 64 << 0;
        QTest::newRow("large packets") << 512 << 0;
        QTest::newRow("v1") << 64 << 64;
        QTest::newRow("v1 that promises too much") << 512 << 64;
    }

    void cmsisDapReadsMemoryInPackets() {
        QFETCH(int, packetSize);
        QFETCH(int, report);
        uint32_t tar = 0;
        const auto chip = [&](const Bytes& c) -> Bytes {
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
        };
        std::unique_ptr<UsbPipe> pipe;
        if (report) pipe = std::make_unique<ReportPipe>(chip, size_t(report));
        else pipe = std::make_unique<ScriptedPipe>(chip);
        CmsisDapProbe probe(std::move(pipe), "fake");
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

    void linuxFindsAnStLinkAndItsEndpoints() {
        FakeFiles files;
        files.addDevice("1-3", "0483", "374b", "STM32 STLink",
                        deviceAndConfiguration() + interface_(0, 0, 0xFF) + endpoint(0x81, 2, 64) + endpoint(0x01, 2, 64)
                            + endpoint(0x82, 2, 64) + interface_(1, 0, 8) + endpoint(0x83, 2, 64) + endpoint(0x03, 2, 64));
        files.addDevice("1-4", "046d", "c52f", "USB Receiver", deviceAndConfiguration() + interface_(0, 0, 3) + endpoint(0x81, 3, 8));
        files.addDevice("1-5", "1366", "0101", "J-Link", {});
        const std::vector<ProbeDescription> probes = findLinuxProbes(files, "/usb");
        QCOMPARE(int(probes.size()), 2);  // the mouse is none
        QVERIFY(probes[0].family == ProbeFamily::StLink);
        QCOMPARE(probes[0].serial, std::string("S1-3"));
        const LinuxProbePath path = LinuxProbePath::fromText(probes[0].path);
        QCOMPARE(path.file, std::string("/dev/bus/usb/001/012"));
        QCOMPARE(int(path.in), 0x81);
        QCOMPARE(int(path.out), 0x01);
        QVERIFY(probes[1].family == ProbeFamily::JLink);
        QVERIFY(probes[1].path.empty());
    }

    void linuxPrefersVersion2OfCmsisDap() {
        // The endpoints are not in the order of their numbers: the later IN endpoint is SWO.
        const Bytes v2 = interface_(1, 0, 0xFF) + endpoint(0x02, 2, 512) + endpoint(0x84, 2, 512) + endpoint(0x83, 2, 512)
                         + interface_(1, 1, 0xFF) + endpoint(0x85, 2, 512);
        FakeFiles files;
        files.addDevice("2-1.4", "36b7", "0204", "CMSIS-DAP V2",
                        deviceAndConfiguration() + interface_(0, 0, 3) + endpoint(0x81, 3, 64) + endpoint(0x01, 3, 64) + v2);
        files.files["/usb/2-1.4:1.0/interface"] = "CMSIS-DAP\n";
        files.files["/usb/2-1.4:1.1/interface"] = "CMSIS-DAP V2\n";
        // Report descriptor of a CMSIS-DAP v1 interface: 64 bytes in, 64 out, 1 byte feature.
        const Bytes report{0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x09, 0x01,
                           0x81, 0x02, 0x95, 0x40, 0x09, 0x01, 0x91, 0x02, 0x95, 0x01, 0x09, 0x01, 0xB1, 0x02, 0xC0};
        const std::string hid = "/usb/2-1.4:1.0/0003:36B7:0204.0007";
        files.files[hid + "/report_descriptor"] = std::string(report.begin(), report.end());
        files.files[hid + "/hidraw/hidraw3/dev"] = "241:3\n";

        std::vector<ProbeDescription> probes = findLinuxProbes(files, "/usb");
        QCOMPARE(int(probes.size()), 1);
        QVERIFY(!probes[0].hid);
        LinuxProbePath path = LinuxProbePath::fromText(probes[0].path);
        QCOMPARE(int(path.interface), 1);
        QCOMPARE(int(path.in), 0x84);
        QCOMPARE(int(path.out), 0x02);
        QCOMPARE(int(path.inSize), 512);

        // The same probe with older firmware, which has only v1.
        const Bytes v1 = deviceAndConfiguration() + interface_(0, 0, 3) + endpoint(0x81, 3, 64) + endpoint(0x01, 3, 64);
        files.files["/usb/2-1.4/descriptors"] = std::string(v1.begin(), v1.end());
        probes = findLinuxProbes(files, "/usb");
        QCOMPARE(int(probes.size()), 1);
        QVERIFY(probes[0].hid);
        path = LinuxProbePath::fromText(probes[0].path);
        QCOMPARE(path.file, std::string("/dev/hidraw3"));
        QCOMPARE(int(path.inSize), 64);
        QCOMPARE(int(path.outSize), 64);
    }

    void linuxSurvivesDamagedDescriptors() {
        const Bytes good = deviceAndConfiguration() + interface_(0, 0, 0xFF) + endpoint(0x81, 2, 64) + endpoint(0x01, 2, 64);
        for (size_t size = 0; size < good.size(); ++size) {
            FakeFiles files;
            files.addDevice("1-1", "0483", "3748", "", Bytes(good.begin(), good.begin() + long(size)));
            const std::vector<ProbeDescription> probes = findLinuxProbes(files, "/usb");
            QCOMPARE(int(probes.size()), 1);
            QVERIFY(probes[0].path.empty());  // seen, but not usable
        }
        QVERIFY(LinuxProbePath::fromText("").file.empty());
        QVERIFY(LinuxProbePath::fromText("/dev/hidraw3|1|2").file.empty());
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
