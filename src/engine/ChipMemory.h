#pragma once

#include <QList>
#include <cstdint>

struct MemoryRegion {
    uint64_t start = 0;
    uint64_t size = 0;
    bool nonVolatile = false;  // flash/NVM (true) or RAM (false)

    uint64_t end() const { return start + size; }
};

// The memory layout of a chip as described by probe-rs or a chip description file.
class ChipMemoryMap {
public:
    QList<MemoryRegion> regions;

    bool isValid() const { return !regions.isEmpty(); }

    // The program flash. Not simply the biggest non-volatile region: probe-rs also lists external
    // flash chips (0x90000000 on many STM32), second addresses of the same flash and option bytes.
    const MemoryRegion* mainFlash() const {
        constexpr uint64_t kUsualStart = 0x08000000;         // STM32, GD32, AT32, APM32 and more
        constexpr uint64_t kEndOfInternalFlash = 0x20000000;  // external flash lies above
        constexpr uint64_t kSmallestProgramFlash = 32 * 1024;
        const auto rank = [](const MemoryRegion& r) {
            if (r.start == kUsualStart) return 3;
            if (r.start >= kEndOfInternalFlash) return 0;
            return r.size >= kSmallestProgramFlash ? 2 : 1;
        };
        const MemoryRegion* best = nullptr;
        for (const MemoryRegion& r : regions) {
            if (!r.nonVolatile) continue;
            if (!best || rank(r) > rank(*best) || (rank(r) == rank(*best) && r.start < best->start)) best = &r;
        }
        return best;
    }

    // Makes one region of flash banks that follow each other, so that both are read and erased and
    // a program may span them.
    void joinFlashBanks() {
        for (bool joined = true; joined;) {
            joined = false;
            for (int i = 0; i < regions.size() && !joined; ++i) {
                for (int j = 0; j < regions.size() && !joined; ++j) {
                    if (i == j || !regions[i].nonVolatile || !regions[j].nonVolatile || regions[i].end() != regions[j].start) continue;
                    regions[i].size += regions[j].size;
                    regions.removeAt(j);
                    joined = true;
                }
            }
        }
    }

    // The first RAM region. Reading RAM works even when flash read-out protection is on.
    const MemoryRegion* firstRam() const {
        for (const MemoryRegion& r : regions) {
            if (!r.nonVolatile) return &r;
        }
        return nullptr;
    }

    // True when [start, start+size) lies completely inside one non-volatile region.
    bool flashContains(uint64_t start, uint64_t size) const {
        for (const MemoryRegion& r : regions) {
            if (r.nonVolatile && start >= r.start && start + size <= r.end()) return true;
        }
        return false;
    }
};
