// Tries erasing, writing and verifying on a real board. It DESTROYS the content of the flash, but
// can save it first and write it back at the end. Not part of the automated tests.
//
//   hardware_nativeflash <file.pack or file.pdsc> <chip> <part of the probe's name or serial>
//                        [speed in kHz] [--backup FILE] [--quick]
#include "core/ChipPack.h"
#include "native/CmsisDapProbe.h"
#include "native/FlashProgrammer.h"
#include "native/StLinkProbe.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

using namespace native;

namespace {

int failures = 0;

template <typename Step>
void step(const char* title, uint64_t bytes, Step action) {
    std::printf("  %-34s ", title);
    std::fflush(stdout);
    const auto start = std::chrono::steady_clock::now();
    std::string result = "ok";
    try {
        action();
    } catch (const std::exception& error) {
        result = std::string("FAILED: ") + error.what();
        ++failures;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("%s  %.2f s", result.c_str(), seconds);
    if (bytes) std::printf("  (%.0f KiB/s)", double(bytes) / 1024 / seconds);
    std::printf("\n");
}

std::vector<uint8_t> randomBytes(size_t size, uint32_t seed) {
    std::vector<uint8_t> data(size);
    for (uint8_t& b : data) {
        seed = seed * 1664525 + 1013904223;
        b = uint8_t(seed >> 24);
    }
    return data;
}

std::vector<uint8_t> readFlash(DebugProbe& probe, uint32_t address, size_t size) {
    std::vector<uint32_t> words(size / 4);
    probe.readMemory(address, words.data(), words.size());
    std::vector<uint8_t> bytes(size);
    for (size_t i = 0; i < size; ++i) bytes[i] = uint8_t(words[i / 4] >> (8 * (i % 4)));
    return bytes;
}

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::printf("usage: %s file.pack chip probe-name-or-serial [kHz] [--backup FILE] [--quick]\n", argv[0]);
        return 2;
    }
    uint32_t speed = 4000;
    std::string backupFile;
    bool quick = false;
    for (int i = 4; i < argc; ++i) {
        if (std::strcmp(argv[i], "--quick") == 0) quick = true;
        else if (std::strcmp(argv[i], "--backup") == 0 && i + 1 < argc) backupFile = argv[++i];
        else speed = uint32_t(std::strtoul(argv[i], nullptr, 10));
    }

    try {
        QString error;
        const ChipPack pack = ChipPack::open(QString::fromLocal8Bit(argv[1]), &error);
        check(!pack.chips().isEmpty(), qPrintable(error));
        const PackChip* chip = pack.findChip(argv[2]);
        check(chip != nullptr, "the pack does not know this chip");
        const PackAlgorithm* entry = chip->flashAlgorithm();
        const std::optional<PackMemory> ram = chip->algorithmRam();
        check(entry && ram, "the pack has no flash algorithm or no RAM for this chip");
        const QByteArray flm = pack.readFile(entry->file, &error);
        check(!flm.isEmpty(), qPrintable(error));
        FlashAlgorithm algorithm = FlashAlgorithm::fromFlm(std::vector<uint8_t>(flm.begin(), flm.end()));
        algorithm.restrictTo(entry->start, entry->size);
        std::printf("%s %s: %s, %s, RAM 0x%08X %u KiB\n", qPrintable(pack.name()), qPrintable(pack.version()),
                    qPrintable(chip->name), qPrintable(entry->file), unsigned(ram->start), unsigned(ram->size / 1024));
        std::printf("%s: 0x%08X, %u KiB, %zu sectors, pages of %u bytes\n", algorithm.name.c_str(),
                    unsigned(algorithm.flashStart), unsigned(algorithm.flashSize / 1024), algorithm.sectors.size(),
                    unsigned(algorithm.pageSize));

        const ProbeDescription* chosen = nullptr;
        const std::vector<ProbeDescription> probes = listUsbProbes();
        for (const ProbeDescription& p : probes) {
            if (p.name.find(argv[3]) != std::string::npos || p.serial.find(argv[3]) != std::string::npos) chosen = &p;
        }
        check(chosen != nullptr, "no such probe");
        std::unique_ptr<DebugProbe> probe;
        if (chosen->family == ProbeFamily::StLink) probe = std::make_unique<StLinkProbe>(openUsbPipe(*chosen));
        else probe = std::make_unique<CmsisDapProbe>(openUsbPipe(*chosen), chosen->name);
        const unsigned actual = probe->setSpeed(speed);
        ArmTarget target(*probe);
        const ConnectReport report = target.connect(ConnectMode::UnderReset);
        std::printf("%s at %u kHz, %s\n", probe->name().c_str(), actual, report.core.c_str());

        FlashProgrammer programmer(target, algorithm, {ram->start, ram->size});
        const uint32_t base = algorithm.flashStart;
        std::vector<uint8_t> backup;
        if (!backupFile.empty()) {
            step("save the old content", algorithm.flashSize, [&] {
                backup = readFlash(*probe, base, algorithm.flashSize);
                std::ofstream out(backupFile, std::ios::binary);
                out.write(reinterpret_cast<const char*>(backup.data()), std::streamsize(backup.size()));
                check(out.good(), "cannot write the backup file");
            });
            if (failures) return 1;  // never erase what could not be saved
        }

        // Odd addresses and lengths, across the border of two sectors of different size.
        const std::vector<FirmwareSegment> small{{base, randomBytes(33333, 1)}, {base + 0xFF01, randomBytes(5001, 2)}};
        step("write 2 odd pieces", 0, [&] { programmer.program(small); });
        step("verify them", 0, [&] { programmer.verify(small); });
        step("verify finds one wrong byte", 0, [&] {
            std::vector<FirmwareSegment> wrong = small;
            wrong[1].data[4321] ^= 0x01;
            try {
                programmer.verify(wrong);
            } catch (const ProbeError& error) {
                check(error.kind() == ProbeError::Kind::Mismatch, error.what());
                return;
            }
            check(false, "the difference was not found");
        });
        step("write over old data", 0, [&] {
            const std::vector<FirmwareSegment> other{{base, randomBytes(33333, 3)}};
            programmer.program(other);
            programmer.verify(other);
        });
        const uint32_t size = quick ? 128 * 1024 : algorithm.flashSize;
        const std::vector<FirmwareSegment> large{{base, randomBytes(size, 4)}};
        step("erase and write a large file", size, [&] { programmer.program(large); });
        step("verify it", size, [&] { programmer.verify(large); });
        step("erase the whole flash", algorithm.flashSize, [&] { programmer.eraseAll(); });
        step("the flash is empty", algorithm.flashSize, [&] {
            const std::vector<uint8_t> all = readFlash(*probe, base, algorithm.flashSize);
            for (uint8_t b : all) check(b == algorithm.emptyValue, "a byte is not empty");
        });
        if (!backup.empty()) {
            const std::vector<FirmwareSegment> old{{base, backup}};
            step("write the old content back", algorithm.flashSize, [&] { programmer.program(old); });
            step("verify it", algorithm.flashSize, [&] { programmer.verify(old); });
        }
        step("restart the chip", 0, [&] { target.reset(); });
        target.disconnect();
    } catch (const std::exception& error) {
        std::printf("FAILED: %s\n", error.what());
        ++failures;
    }
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
