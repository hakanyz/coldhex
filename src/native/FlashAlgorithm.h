#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace native {

// A flash algorithm from a CMSIS-Pack (.FLM file): the chip maker's own small program that erases
// and writes the flash. It is loaded into the RAM of the chip and called from there.
struct FlashAlgorithm {
    struct Sector {
        uint32_t address = 0;  // in the memory map of the chip
        uint32_t size = 0;
    };

    std::string name;           // for example "STM32F4xx 1MB Flash"
    uint32_t flashStart = 0;
    uint32_t flashSize = 0;
    uint32_t pageSize = 0;      // the largest block ProgramPage takes
    uint8_t emptyValue = 0xFF;  // what an erased byte reads as
    uint32_t programTimeoutMs = 0;
    uint32_t eraseTimeoutMs = 0;
    std::vector<Sector> sectors;  // every sector, in ascending order

    // The program as it has to lie in RAM; it runs at any address. The offsets below count from
    // its first byte.
    std::vector<uint8_t> code;
    uint32_t staticData = 0;  // where its variables are (goes into register R9)
    uint32_t init = 0;
    uint32_t uninit = 0;
    uint32_t eraseSector = 0;
    uint32_t programPage = 0;
    std::optional<uint32_t> eraseChip;

    // Reads the content of a .FLM file. Throws std::runtime_error when it is not a usable one.
    static FlashAlgorithm fromFlm(const std::vector<uint8_t>& file);

    // Forgets every sector that is not completely inside [start, start + size). One algorithm often
    // serves chips of several sizes, and the flash it describes may be larger than the real one.
    // Throws std::runtime_error when nothing is left.
    void restrictTo(uint32_t start, uint32_t size);

    uint32_t flashEnd() const { return flashStart + flashSize; }
    // The sectors that contain at least one byte of [start, start + size).
    std::vector<Sector> sectorsIn(uint32_t start, uint32_t size) const;
};

}  // namespace native
