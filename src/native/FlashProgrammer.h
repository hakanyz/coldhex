#pragma once

#include "ArmTarget.h"
#include "FlashAlgorithm.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace native {

// A piece of firmware and where it belongs.
struct FirmwareSegment {
    uint32_t address = 0;
    std::vector<uint8_t> data;
};

struct RamArea {
    uint32_t start = 0;
    uint32_t size = 0;
};

enum class FlashStep { Erase, Program, Verify };

// Erases, writes and verifies the flash of a chip with the algorithm of its maker.
//
// Every operation restarts the chip and stops it first, so that the program on it cannot get in
// the way. Afterwards the chip stays stopped: call ArmTarget::reset() to start the new program.
class FlashProgrammer {
public:
    // Called after every sector, page or block with the bytes done so far and in total.
    // Return false to cancel; the running operation then ends with ProbeError::Kind::Cancelled.
    using Progress = std::function<bool(FlashStep step, uint64_t done, uint64_t total)>;

    FlashProgrammer(ArmTarget& target, const FlashAlgorithm& algorithm, RamArea ram);

    void setProgress(Progress progress) { m_progress = std::move(progress); }

    // Erases the whole flash the algorithm is made for.
    void eraseAll();
    // Erases every sector that contains a byte of the range.
    void eraseRange(uint32_t start, uint32_t size);
    // Erases the sectors the firmware touches, then writes it. Other bytes in these sectors are
    // empty afterwards.
    void program(const std::vector<FirmwareSegment>& firmware);
    // Compares the flash with the firmware; throws ProbeError::Kind::Mismatch at the first difference.
    void verify(const std::vector<FirmwareSegment>& firmware);

private:
    enum class Function : uint32_t { Erase = 1, Program = 2 };  // the argument of Init and UnInit

    struct Page {
        uint32_t address;
        std::vector<uint8_t> data;
    };

    void begin(Function function);
    void end(Function function);
    // Calls a function of the algorithm and returns what it returns (0 = success).
    uint32_t call(uint32_t function, uint32_t a, uint32_t b, uint32_t c, uint32_t timeoutMs);
    void start(uint32_t function, uint32_t a, uint32_t b, uint32_t c);
    uint32_t finish(uint32_t timeoutMs);
    void eraseSectors(const std::vector<FlashAlgorithm::Sector>& sectors);
    std::vector<Page> pagesOf(const std::vector<FirmwareSegment>& firmware) const;
    void checkInsideFlash(uint32_t start, uint64_t size) const;
    void writeBytes(uint32_t address, const std::vector<uint8_t>& bytes);
    void report(FlashStep step, uint64_t done, uint64_t total);

    ArmTarget& m_target;
    DebugProbe& m_probe;
    const FlashAlgorithm m_algorithm;
    Progress m_progress;
    // Where things lie in the RAM of the chip.
    uint32_t m_returnAddress = 0;  // a breakpoint instruction: functions return to it
    uint32_t m_codeAddress = 0;
    uint32_t m_buffers[2] = {0, 0};
    uint32_t m_stackTop = 0;
};

}  // namespace native
