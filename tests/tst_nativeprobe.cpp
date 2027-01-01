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
    MemoryPort port;
    std::map<std::pair<int, uint32_t>, uint32_t> others;  // what else was written: (port, address) -> value
    bool refuseOtherPorts = false;
    uint32_t stoppedAt = 0;  // by a breakpoint after a restart
    int mailbox = -1;        // the boot program closes the way to the core at every restart
    bool closed = false;
    struct PortWrite { int ap; int address; uint32_t value; };
    std::vector<PortWrite> portWrites;
    int pinPulls = 0;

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
        if (asserted) ++pinPulls;
    }
    uint32_t readDp(uint8_t) override { return 0x2BA01477; }
    void writeDp(uint8_t, uint32_t) override {}
    uint32_t readAp(uint8_t ap, uint8_t address) override {
        if (ap == 0 && address == 0xFC) return 0x24770011;
        if (ap == 0 && address == 0x00) return closed ? 0 : 1u << 6;
        return 0;
    }
    void writeAp(uint8_t ap, uint8_t address, uint32_t value) override {
        portWrites.push_back({ap, address, value});
        if (ap == mailbox && address == 0x04 && value == 7) closed = false;
    }
    void writeHalfword(uint32_t, uint16_t) override {}
    void useMemoryPort(const MemoryPort& wanted) override { port = wanted; }
    void readMemory(uint32_t address, uint32_t* words, size_t) override {
        checkPort();
        if (address == 0xE000ED00) *words = 0x410FC241;
        else if (address == 0xE000EDFC) *words = demcr;
        else if (address == 0xE000EDF0) {
            if (pinWired && pinLow) resetSeen = true;
            *words = (debugOn ? 1u : 0u) | 1u << 16 | (halted ? 1u << 17 : 0u) | (resetSeen ? 1u << 25 : 0u);
            resetSeen = false;
        } else *words = others[{port.number, address}];
    }
    void writeMemory(uint32_t address, const uint32_t* words, size_t) override {
        checkPort();
        others[{port.number, address}] = *words;
        if (address == 0xE000EDFC) demcr = *words;
        if (address == 0xE000EDF0 && (*words >> 16) == 0xA05F) {
            debugOn = (*words & 1) != 0;
            halted = debugOn && (*words & 2) != 0;
        }
        if (address == 0xE000ED0C && *words == 0x05FA0004) restart();
    }

private:
    void checkPort() const {
        if (closed) throw ProbeError(ProbeError::Kind::Fault, "closed");
        if (refuseOtherPorts && port.number != 0) throw ProbeError(ProbeError::Kind::Fault, "no such port");
    }
    void restart() {
        ++restarts;
        resetSeen = true;
        closed = mailbox >= 0;
        if (closed) debugOn = halted = false;
        halted = debugOn && (demcr & 1) != 0;  // the catch needs debugging switched on
        const uint32_t breakpoint = others[{0, 0xE0002008}];
        if (!halted && debugOn && others[{0, 0xE0002000}] == 3 && (breakpoint & 1)) {
            halted = true;
            const bool version1 = (breakpoint >> 30) != 0;
            stoppedAt = version1 ? (breakpoint & 0x1FFFFFFC) | ((breakpoint >> 31) ? 2 : 0) : breakpoint & ~1u;
        }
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

    void keepsASleepingChipReachable() {
        const ChipAccess access = ChipAccess::forChip("stm32h743zi", "armv7em", 0);
        const auto bits = std::make_pair(2, 0xE00E1004u);  // behind port 2, the core is behind port 0
        FakeChipProbe probe;
        probe.others[bits] = 1u << 28;
        {
            ArmTarget target(probe, access);
            target.connect(ConnectMode::Normal);
            QCOMPARE(probe.others[bits], 1u << 28 | 0x60003Fu);
            QCOMPARE(int(probe.port.number), 0);
        }
        QCOMPARE(probe.others[bits], 1u << 28);  // as it was

        FakeChipProbe without;  // it must also work when these accesses are refused
        without.refuseOtherPorts = true;
        ArmTarget target(without, access);
        QVERIFY(target.connect(ConnectMode::UnderReset).halted);
    }

    void stopsAtTheProgramWhenTheChipHasABootProgram() {
        const ChipAccess access = ChipAccess::forChip("EFR32MG21A010F1024IM32", "armv8m", 0);
        const auto at = [](uint32_t address) { return std::make_pair(0, address); };
        FakeChipProbe probe;
        probe.others[at(4)] = 0x00001235;        // the program starts at 0x1234
        probe.others[at(0xE0002000)] = 1u << 28;  // breakpoint unit, version 2
        ArmTarget target(probe, access);
        const ConnectReport report = target.connect(ConnectMode::UnderReset);
        QVERIFY(report.halted);
        QCOMPARE(probe.stoppedAt, 0x1234u);
        QCOMPARE(probe.others[at(0xE0002008)], 0u);  // the breakpoint is gone again
        QVERIFY(!probe.pinLow);

        FakeChipProbe old;  // version 1 counts in words and marks the half
        old.others[at(4)] = 0x00001237;
        ArmTarget oldTarget(old, ChipAccess::forChip("EFR32MG12P432F1024GL125", "armv7em", 0));
        oldTarget.connect(ConnectMode::Normal);
        oldTarget.resetAndHalt();
        QCOMPARE(old.stoppedAt, 0x1236u);

        FakeChipProbe empty;  // no program: the usual stop at the vector
        empty.others[at(4)] = 0xFFFFFFFF;
        ArmTarget emptyTarget(empty, access);
        emptyTarget.connect(ConnectMode::Normal);
        emptyTarget.resetAndHalt();
        QVERIFY(emptyTarget.isHalted());
        QCOMPARE(empty.stoppedAt, 0u);
    }

    void doesTheExtraStepsOfAChip() {
        const auto at = [](uint32_t address) { return std::make_pair(0, address); };
        const ChipAccess xmc = ChipAccess::forChip("XMC4500-F144x1024", "armv7em", 0);
        FakeChipProbe probe;  // the boot program is asked to start from flash, and is waited for
        probe.others[at(0x0C000004)] = 0x08000201;
        probe.others[at(0x50004000)] = 0x86A0C0;
        probe.others[at(0x50004010)] = 0x00000F03;
        ArmTarget target(probe, xmc);
        QVERIFY(target.connect(ConnectMode::UnderReset).halted);
        QCOMPARE(probe.stoppedAt, 0x08000200u);
        QCOMPARE(probe.others[at(0x50004010)], 0x00000003u);
        QCOMPARE(probe.others[at(0x50004408)], 1u);

        FakeChipProbe never;  // a boot program that hangs is reported
        never.others[at(0x0C000004)] = 0x08000201;
        ArmTarget hanging(never, xmc);
        hanging.connect(ConnectMode::Normal);
        QVERIFY_EXCEPTION_THROWN(hanging.resetAndHalt(), ProbeError);

        FakeChipProbe sam;
        ArmTarget samTarget(sam, ChipAccess::forChip("ATSAMD21G18A", "armv6m", 0));
        samTarget.connect(ConnectMode::Normal);
        QCOMPARE(sam.others[at(0x41002100)], 0x200u);  // lets the core go
    }

    void asksAnNxpBootProgramToOpenTheDoor() {
        FakeChipProbe probe;
        probe.mailbox = 2;
        ArmTarget target(probe, ChipAccess::forChip("LPC55S69JBD100", "armv8m", 0));
        target.connect(ConnectMode::Normal);
        QVERIFY(probe.portWrites.empty());  // the door is open: asking would stop the program
        target.resetAndHalt();
        QVERIFY(target.isHalted());
        QCOMPARE(int(probe.portWrites.size()), 2);
        QCOMPARE(probe.portWrites[0].ap, 2);
        QCOMPARE(probe.portWrites[0].value, 0x21u);
        QCOMPARE(probe.portWrites[1].value, 7u);

        FakeChipProbe locked;  // nobody answers
        locked.mailbox = 9;
        locked.closed = true;
        ArmTarget other(locked, ChipAccess::forChip("LPC55S69JBD100", "armv8m", 0));
        QVERIFY_EXCEPTION_THROWN(other.connect(ConnectMode::Normal), ProbeError);
    }

    void keepsAnMspm0Awake() {
        FakeChipProbe probe;
        {
            ArmTarget target(probe, ChipAccess::forChip("MSPM0G3507", "armv6m", 0));
            target.connect(ConnectMode::Normal);
            QCOMPARE(probe.portWrites.back().ap, 4);
            QCOMPARE(probe.portWrites.back().value, 0x00180008u);
            // The chip comes back in its boot program although it has a program of its own.
            probe.others[std::make_pair(0, 4u)] = 0x00000201;
            target.reset();
            QCOMPARE(probe.others[std::make_pair(0, 0x400B0300u)], 4u);
            QCOMPARE(probe.others[std::make_pair(0, 0x400B0304u)], 0xE4000001u);
            QVERIFY(!target.isHalted());
        }
        QCOMPARE(probe.portWrites.back().value, 0x00080000u);  // may sleep again
    }

    void leavesTheResetPinOfNordicChipsAlone() {
        FakeChipProbe probe;
        ArmTarget target(probe, ChipAccess::forChip("nRF52840_xxAA", "armv7em", 0));
        QVERIFY(target.connect(ConnectMode::UnderReset).halted);
        QCOMPARE(probe.pinPulls, 0);
        QCOMPARE(probe.restarts, 1);
    }

    void knowsTheWayToAChip() {
        QVERIFY(ChipAccess::forChip("STM32F407VG", "armv7em", 0).keepAwake.empty());
        const ChipAccess h5 = ChipAccess::forChip("STM32H563ZI", "armv8m", 1);
        QCOMPARE(int(h5.port.number), 1);
        QVERIFY(h5.port.trustZone);
        QCOMPARE(int(h5.keepAwake.at(0).port), 1);
        QCOMPARE(int(ChipAccess::forChip("STM32H7S3L8", "armv7em", 1).keepAwake.at(0).port), 1);  // has no port 2
    }

    void stLinkUsesTheChosenPort() {
        std::vector<int> opened, used;
        StLinkProbe probe(std::make_unique<ScriptedPipe>([&](const Bytes& c) -> Bytes {
            if (c[0] == 0xF1) return {0x29, 0x40, 0x83, 0x04, 0x48, 0x37};
            if (c[0] == 0xF5) return {1, 0};
            if (c[0] == 0xF2 && c[1] == 0x4B) { opened.push_back(c[2]); return {0x80, 0}; }
            if (c[0] == 0xF2 && c[1] == 0x07) { used.push_back(c[8]); return Bytes(4, 0); }
            if (c[0] == 0xF2 && c[1] == 0x08) { used.push_back(c[8]); return {}; }
            if (c[0] == 0xF2 && c[1] == 0x3E) return Bytes(12, 0x80);
            return {};
        }));
        probe.readWord(0x20000000);
        probe.useMemoryPort({2, false});
        probe.readWord(0x20000000);
        probe.writeWord(0x20000000, 1);
        QCOMPARE(opened, (std::vector<int>{0, 2}));
        QCOMPARE(used, (std::vector<int>{0, 2, 2}));
    }

    void cmsisDapUsesTheChosenPort_data() {
        QTest::addColumn<bool>("secureAllowed");
        QTest::newRow("secure") << true;
        QTest::newRow("not secure") << false;
    }

    void cmsisDapUsesTheChosenPort() {
        QFETCH(bool, secureAllowed);
        uint32_t select = 0;
        std::map<uint32_t, uint32_t> csw;  // port -> value
        CmsisDapProbe probe(std::make_unique<ScriptedPipe>([&](const Bytes& c) -> Bytes {
            if (c[0] == 0x00) return {0, 0};
            if (c[0] != 0x05) return {c[0], 0};
            Bytes answer{5, c[2], 1};
            size_t at = 3;
            for (int i = 0; i < c[2]; ++i) {
                const uint8_t request = c[at++];
                if (request & 0x02) {
                    const uint32_t value = request == 0x03 && secureAllowed ? 1u << 23 : 0;  // CSW
                    for (int b = 0; b < 4; ++b) answer.push_back(uint8_t(value >> (8 * b)));
                    continue;
                }
                const uint32_t value = c[at] | c[at + 1] << 8 | c[at + 2] << 16 | uint32_t(c[at + 3]) << 24;
                if (request == 0x08) select = value;              // DP SELECT
                if (request == 0x01) csw[select >> 24] = value;  // AP CSW
                at += 4;
            }
            return answer;
        }), "fake");
        probe.readWord(0x20000000);
        QCOMPARE(csw.at(0), 0x23000012u);  // a chip without TrustZone is not asked
        probe.useMemoryPort({1, true});
        probe.readWord(0x20000000);
        QCOMPARE(csw.at(1), secureAllowed ? 0x23000012u : 0x63000012u);
        QCOMPARE(select >> 24, 1u);
        probe.writeHalfword(0x20000000, 7);
        QCOMPARE(csw.at(1), secureAllowed ? 0x23000001u : 0x63000001u);
        probe.readWord(0x20000000);  // and back to words
        QCOMPARE(csw.at(1), secureAllowed ? 0x23000012u : 0x63000012u);
    }

    void cmsisDapWakesAndCallsAChip() {
        // Collects the bits that are sent, and answers only after the wake-up code.
        std::vector<Bytes> sent;
        std::vector<uint32_t> selects;
        bool awake = false;
        CmsisDapProbe probe(std::make_unique<ScriptedPipe>([&](const Bytes& c) -> Bytes {
            if (c[0] == 0x00) return {0, 0};
            if (c[0] == 0x02) return {2, 1};
            if (c[0] == 0x12) {
                sent.emplace_back(c.begin() + 1, c.end());
                if (c[1] == 12 && c[2] == 0xA0 && c[3] == 0x01) awake = true;
                return {0x12, 0};
            }
            if (c[0] != 0x05) return {c[0], 0};
            if (!awake) return {5, 0, 7};  // nobody there
            Bytes answer{5, c[2], 1};
            size_t at = 3;
            for (int i = 0; i < c[2]; ++i) {
                const uint8_t request = c[at++];
                if (request & 0x02) {
                    answer.insert(answer.end(), {0, 0, 0, 0xF0});  // powered up
                    continue;
                }
                if (request == 0x08) selects.push_back(c[at] | c[at + 1] << 8 | c[at + 2] << 16 | uint32_t(c[at + 3]) << 24);
                at += 4;
            }
            return answer;
        }), "fake");
        probe.attach();
        QVERIFY(awake);
        const auto called = [&]() { return std::count_if(sent.begin(), sent.end(), [](const Bytes& b) { return b[0] == 8 && b[1] == 0x99; }); };
        QCOMPARE(int(called()), 0);  // a chip of its own is not called by number

        probe.useMemoryPort({0, true, 0xF0002000});  // the newer debug port has addresses
        selects.clear();
        probe.readWord(0x20000000);
        QCOMPARE(selects, (std::vector<uint32_t>{0xF0002D00}));

        sent.clear();
        probe.useTarget(0x01002927);
        probe.attach();
        QCOMPARE(int(called()), 1);
        const auto request = std::find_if(sent.begin(), sent.end(), [](const Bytes& b) { return b[0] == 8 && b[1] == 0x99; });
        QCOMPARE(int((request + 1)->at(0)), 5);                                  // time for the missing answer
        QVERIFY(*(request + 2) == (Bytes{32, 0x27, 0x29, 0x00, 0x01}));
        QVERIFY(*(request + 3) == (Bytes{1, 0}));                                // 8 ones: even
    }

    void anStLinkSaysWhatItCannotReach() {
        StLinkProbe probe(stLink([](const Bytes&) -> Bytes { return {}; }));
        QVERIFY_EXCEPTION_THROWN(probe.useMemoryPort({0, true, 0xF0002000}), ProbeError);
        QVERIFY_EXCEPTION_THROWN(probe.useTarget(0x01002927), ProbeError);
        probe.useTarget(0);
    }

    void restartsThroughAnotherPort() {
        FakeChipProbe probe;
        ArmTarget target(probe, ChipAccess::forChip("PSC3M3EDABQ1", "armv8m", 0, 0xF0002000));
        target.connect(ConnectMode::Normal);
        target.resetAndHalt();
        QVERIFY(target.isHalted());
        QCOMPARE(probe.others[std::make_pair(0, 0x52200410u)], 1u);
        QCOMPARE(probe.port.address, 0xF0002000u);  // and back at the core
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
