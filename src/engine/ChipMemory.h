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

    // Cortex-M chips have their own flash below this address (ARM calls this part "Code"). Flash
    // above it is an external chip, which is often listed too and much larger.
    static constexpr uint64_t kEndOfInternalFlash = 0x20000000;

    // The program flash: the biggest non-volatile region inside the chip.
    const MemoryRegion* mainFlash() const {
        const MemoryRegion* best = nullptr;
        for (const MemoryRegion& r : regions) {
            if (!r.nonVolatile) continue;
            const bool internal = r.start < kEndOfInternalFlash;
            const bool bestInternal = best && best->start < kEndOfInternalFlash;
            if (!best || (internal && !bestInternal) || (internal == bestInternal && r.size > best->size)) best = &r;
        }
        return best;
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
