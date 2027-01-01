// Tries the native probe drivers on every probe that is plugged in. Not part of the automated
// tests, because it needs hardware. It restarts the chip, but never writes to its flash.
//
//   hardware_nativeprobe [speed in kHz] [--no-reset]
#include "native/ArmTarget.h"
#include "native/CmsisDapProbe.h"
#include "native/StLinkProbe.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace native;

namespace {

int failures = 0;

template <typename Step>
void step(const char* title, Step action) {
    const auto start = std::chrono::steady_clock::now();
    std::string result;
    try {
        result = action();
    } catch (const ProbeError& error) {
        result = std::string("FAILED: ") + error.what();
        ++failures;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    std::printf("  %-28s %s  (%lld ms)\n", title, result.c_str(), static_cast<long long>(ms.count()));
}

std::string hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08X", unsigned(value));
    return text;
}

std::string describe(const ConnectReport& r) {
    return r.core + ", DP " + hex(r.debugPortId) + (r.halted ? ", halted" : ", running");
}

void check(bool ok, const char* what) {
    if (!ok) throw ProbeError(ProbeError::Kind::Protocol, what);
}

}  // namespace

int main(int argc, char** argv) {
    uint32_t speed = 1000;
    bool resets = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--no-reset") == 0) resets = false;
        else speed = uint32_t(std::strtoul(argv[i], nullptr, 10));
    }

    const std::vector<ProbeDescription> probes = listUsbProbes();
    std::printf("%zu probe(s) found\n", probes.size());
    for (const ProbeDescription& description : probes) {
        std::printf("\n%s  %04X:%04X  serial %s\n", description.name.c_str(), unsigned(description.vendorId),
                    unsigned(description.productId), description.serial.c_str());
        try {
            std::unique_ptr<DebugProbe> probe;
            if (description.family == ProbeFamily::StLink) probe = std::make_unique<StLinkProbe>(openUsbPipe(description));
            else probe = std::make_unique<CmsisDapProbe>(openUsbPipe(description), description.name);
            const std::optional<double> volts = probe->targetVoltage();
            std::printf("  %s, firmware %s, %u kHz, target %s\n", probe->name().c_str(), probe->firmware().c_str(),
                        unsigned(probe->setSpeed(speed)), volts ? (std::to_string(*volts) + " V").c_str() : "voltage unknown");

            ArmTarget target(*probe);
            step("normal connect", [&] { return describe(target.connect(ConnectMode::Normal)); });
            step("DBGMCU_IDCODE (STM32)", [&] { return hex(probe->readWord(0xE0042000)); });
            step("read 64 KiB of flash twice", [&] {
                std::vector<uint32_t> first(16384), second(16384);
                probe->readMemory(0x08000000, first.data(), first.size());
                probe->readMemory(0x08000000, second.data(), second.size());
                check(first == second, "the two reads differ");
                uint32_t sum = 0;
                for (uint32_t word : first) sum = sum * 31 + word;
                return "vectors " + hex(first[0]) + " " + hex(first[1]) + ", checksum " + hex(sum);
            });
            step("16-bit writes to RAM", [&] {
                const uint32_t ram = 0x2000FF00;
                const uint32_t old = probe->readWord(ram);
                probe->writeWord(ram, 0x11223344);
                probe->writeHalfword(ram, 0xAAAA);
                check(probe->readWord(ram) == 0x1122AAAA, "wrong lower half");
                probe->writeHalfword(ram + 2, 0xBBCC);
                check(probe->readWord(ram) == 0xBBCCAAAA, "wrong upper half");
                probe->writeWord(ram, old);
                return std::string("both halves right");
            });
            step("refused address, then again", [&] {
                std::string note = "no error for a bad address";
                try {
                    probe->readWord(0x30000000);  // nothing is there on an STM32F4
                } catch (const ProbeError& error) {
                    note = std::string("\"") + error.what() + "\"";
                }
                check((probe->readWord(0xE000ED00) >> 24) == 0x41, "the chip is lost after a refused access");
                return note + ", chip still answers";
            });
            if (resets) {
                step("reset and halt", [&] {
                    target.resetAndHalt();
                    check(target.isHalted(), "not halted");
                    return std::string("halted at the reset vector");
                });
                step("reset and run", [&] {
                    target.reset();
                    check(!target.isHalted(), "still halted");
                    return std::string("running");
                });
                step("disconnect", [&] { target.disconnect(); return std::string("ok"); });
                for (int round = 0; round < 5; ++round) {
                    step("connect under reset", [&] {
                        const ConnectReport r = target.connect(ConnectMode::UnderReset);
                        check(r.halted, "not halted");
                        target.disconnect();
                        return describe(r) + (r.resetPinWorks ? ", reset pin works" : ", reset pin has NO effect: software reset used");
                    });
                }
                step("normal connect afterwards", [&] { return describe(target.connect(ConnectMode::Normal)); });
            }
            step("disconnect", [&] { target.disconnect(); return std::string("ok"); });
        } catch (const ProbeError& error) {
            std::printf("  FAILED: %s\n", error.what());
            ++failures;
        }
    }
    std::printf("\n%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
