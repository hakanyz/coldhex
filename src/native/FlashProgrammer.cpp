#include "FlashProgrammer.h"

#include <algorithm>
#include <cstdio>
#include <map>

namespace native {
namespace {

constexpr uint32_t kStackSize = 1024;
constexpr uint32_t kSmallestStack = 512;  // for chips with very little RAM
constexpr uint32_t kBreakpoints = 0xBE00BE00;  // two BKPT instructions
constexpr uint32_t kVerifyBlock = 16 * 1024;

// Core registers, by the number the debug hardware uses.
constexpr int R9 = 9;
constexpr int SP = 13;
constexpr int LR = 14;
constexpr int PC = 15;
constexpr int XPSR = 16;
constexpr uint32_t kThumb = 0x01000000;

uint32_t alignUp(uint32_t value, uint32_t to) {
    return (value + to - 1) / to * to;
}

std::string hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08X", unsigned(value));
    return text;
}

}  // namespace

FlashProgrammer::FlashProgrammer(ArmTarget& target, const FlashAlgorithm& algorithm, RamArea ram)
    : m_target(target), m_probe(target.probe()), m_algorithm(algorithm) {
    // code and variables | breakpoint | page buffer 1 | page buffer 2 | stack
    m_codeAddress = algorithm.loadAddress ? *algorithm.loadAddress : alignUp(ram.start, 8);
    m_returnAddress = alignUp(m_codeAddress + uint32_t(algorithm.code.size()), 8);
    m_buffers[0] = m_returnAddress + 8;

    const uint64_t ramEnd = uint64_t(ram.start) + ram.size;
    const uint32_t stack = std::max(algorithm.stackSize, kStackSize);
    const uint32_t smallStack = algorithm.stackSize != 0 ? algorithm.stackSize : kSmallestStack;
    const auto fits = [&](uint32_t buffers, uint32_t stackSize) {
        m_buffers[1] = m_buffers[0] + (buffers - 1) * algorithm.pageSize;
        m_stackTop = alignUp(m_buffers[1] + algorithm.pageSize, 8) + alignUp(stackSize, 8);
        return m_codeAddress >= ram.start && m_stackTop <= ramEnd;
    };
    if (!fits(2, stack) && !fits(1, stack) && !fits(1, smallStack)) {
        throw ProbeError(ProbeError::Kind::Unsupported, "the RAM of the chip is too small for its flash algorithm");
    }
}

void FlashProgrammer::report(FlashStep step, uint64_t done, uint64_t total) {
    if (m_progress && !m_progress(step, done, total)) throw ProbeError(ProbeError::Kind::Cancelled, "cancelled");
}

void FlashProgrammer::checkInsideFlash(uint32_t start, uint64_t size) const {
    if (start < m_algorithm.flashStart || start + size > uint64_t(m_algorithm.flashStart) + m_algorithm.flashSize) {
        throw ProbeError(ProbeError::Kind::Unsupported,
                         "the range " + hex(start) + " to " + hex(uint32_t(start + size - 1)) + " is not inside the flash ("
                             + hex(m_algorithm.flashStart) + " to " + hex(m_algorithm.flashEnd() - 1) + ")");
    }
}

void FlashProgrammer::writeBytes(uint32_t address, const std::vector<uint8_t>& bytes) {
    std::vector<uint32_t> words((bytes.size() + 3) / 4, 0);
    for (size_t i = 0; i < bytes.size(); ++i) words[i / 4] |= uint32_t(bytes[i]) << (8 * (i % 4));
    m_probe.writeMemory(address, words.data(), words.size());
}

void FlashProgrammer::begin(Function function) {
    m_target.resetAndHalt();
    m_target.catchFaults();
    m_probe.writeWord(m_returnAddress, kBreakpoints);
    writeBytes(m_codeAddress, m_algorithm.code);
    // A damaged algorithm could do anything to the chip, so make sure it arrived.
    std::vector<uint32_t> readBack((m_algorithm.code.size() + 3) / 4);
    m_probe.readMemory(m_codeAddress, readBack.data(), readBack.size());
    for (size_t i = 0; i < m_algorithm.code.size(); ++i) {
        if (uint8_t(readBack[i / 4] >> (8 * (i % 4))) != m_algorithm.code[i]) {
            throw ProbeError(ProbeError::Kind::Mismatch, "the flash algorithm could not be loaded into RAM at " + hex(m_codeAddress));
        }
    }
    // The clock argument is 0: the chip has just been restarted and runs from its own oscillator.
    if (m_algorithm.init && call(*m_algorithm.init, m_algorithm.flashStart, 0, uint32_t(function), 3000) != 0) {
        throw ProbeError(ProbeError::Kind::Flash, "the flash algorithm could not prepare the chip");
    }
}

void FlashProgrammer::end(Function function) {
    if (m_algorithm.uninit && call(*m_algorithm.uninit, uint32_t(function), 0, 0, 3000) != 0) {
        throw ProbeError(ProbeError::Kind::Flash, "the flash algorithm could not finish its work");
    }
}

void FlashProgrammer::start(uint32_t function, uint32_t a, uint32_t b, uint32_t c) {
    m_target.writeRegisters({{0, a},
                             {1, b},
                             {2, c},
                             {R9, m_codeAddress + m_algorithm.staticData},
                             {SP, m_stackTop},
                             {LR, m_returnAddress | 1},
                             {XPSR, kThumb},
                             {PC, m_codeAddress + function}});
    m_target.run();
}

uint32_t FlashProgrammer::finish(uint32_t timeoutMs) {
    m_target.waitForHalt("the flash algorithm did not finish in time", std::chrono::milliseconds(timeoutMs));
    const uint32_t stoppedAt = m_target.readRegister(PC);
    if (stoppedAt != m_returnAddress) {
        throw ProbeError(ProbeError::Kind::Flash, "the flash algorithm crashed at " + hex(stoppedAt));
    }
    return m_target.readRegister(0);
}

uint32_t FlashProgrammer::call(uint32_t function, uint32_t a, uint32_t b, uint32_t c, uint32_t timeoutMs) {
    start(function, a, b, c);
    return finish(timeoutMs);
}

void FlashProgrammer::eraseSectors(const std::vector<FlashAlgorithm::Sector>& sectors) {
    uint64_t total = 0;
    for (const FlashAlgorithm::Sector& s : sectors) total += s.size;

    begin(Function::Erase);
    uint64_t done = 0;
    report(FlashStep::Erase, 0, total);
    for (const FlashAlgorithm::Sector& s : sectors) {
        if (call(m_algorithm.eraseSector, s.address, 0, 0, std::max<uint32_t>(m_algorithm.eraseTimeoutMs, 1000)) != 0) {
            throw ProbeError(ProbeError::Kind::Flash,
                             "the sector at " + hex(s.address) + " could not be erased; it may be write-protected");
        }
        done += s.size;
        report(FlashStep::Erase, done, total);
    }
    end(Function::Erase);
}

void FlashProgrammer::eraseAll() {
    // Sector by sector even if there is an EraseChip function: that one can also erase areas
    // outside this algorithm's flash, and it shows no progress.
    eraseSectors(m_algorithm.sectors);
}

void FlashProgrammer::eraseRange(uint32_t start, uint32_t size) {
    if (size == 0) return;
    checkInsideFlash(start, size);
    eraseSectors(m_algorithm.sectorsIn(start, size));
}

// Cuts the firmware into pages. Bytes the firmware does not define get the empty value, and pages
// with nothing but empty bytes are left out, since the flash was erased just before.
std::vector<FlashProgrammer::Page> FlashProgrammer::pagesOf(const std::vector<FirmwareSegment>& firmware) const {
    std::map<uint32_t, std::vector<uint8_t>> pages;
    const uint32_t size = m_algorithm.pageSize;
    for (const FirmwareSegment& segment : firmware) {
        for (size_t i = 0; i < segment.data.size();) {
            const uint32_t offset = segment.address + uint32_t(i) - m_algorithm.flashStart;
            const uint32_t inPage = offset % size;
            const size_t part = std::min<size_t>(size - inPage, segment.data.size() - i);
            std::vector<uint8_t>& page = pages[m_algorithm.flashStart + offset - inPage];
            if (page.empty()) page.assign(size, m_algorithm.emptyValue);
            std::copy_n(segment.data.begin() + long(i), part, page.begin() + inPage);
            i += part;
        }
    }
    std::vector<Page> result;
    for (auto& [address, data] : pages) {
        const bool empty = std::all_of(data.begin(), data.end(), [&](uint8_t b) { return b == m_algorithm.emptyValue; });
        if (!empty) result.push_back({address, std::move(data)});
    }
    return result;
}

void FlashProgrammer::program(const std::vector<FirmwareSegment>& firmware) {
    // Everything is checked before the first byte is erased.
    std::map<uint32_t, FlashAlgorithm::Sector> sectors;
    for (const FirmwareSegment& segment : firmware) {
        if (segment.data.empty()) continue;
        checkInsideFlash(segment.address, segment.data.size());
        for (const FlashAlgorithm::Sector& s : m_algorithm.sectorsIn(segment.address, uint32_t(segment.data.size()))) {
            sectors[s.address] = s;
        }
    }
    if (sectors.empty()) return;
    std::vector<FlashAlgorithm::Sector> list;
    for (const auto& entry : sectors) list.push_back(entry.second);
    const std::vector<Page> pages = pagesOf(firmware);

    eraseSectors(list);

    // While the chip writes one page, the next one is already sent to the other buffer.
    begin(Function::Program);
    const uint64_t total = uint64_t(pages.size()) * m_algorithm.pageSize;
    const uint32_t timeout = std::max<uint32_t>(m_algorithm.programTimeoutMs, 1000);
    const bool twoBuffers = m_buffers[0] != m_buffers[1];
    report(FlashStep::Program, 0, total);
    for (size_t i = 0; i < pages.size(); ++i) {
        if (i == 0 || !twoBuffers) writeBytes(m_buffers[i % 2], pages[i].data);
        start(m_algorithm.programPage, pages[i].address, m_algorithm.pageSize, m_buffers[i % 2]);
        if (twoBuffers && i + 1 < pages.size()) writeBytes(m_buffers[(i + 1) % 2], pages[i + 1].data);
        if (finish(timeout) != 0) {
            throw ProbeError(ProbeError::Kind::Flash,
                             "the page at " + hex(pages[i].address) + " could not be written; it may be write-protected");
        }
        report(FlashStep::Program, uint64_t(i + 1) * m_algorithm.pageSize, total);
    }
    end(Function::Program);
}

void FlashProgrammer::verify(const std::vector<FirmwareSegment>& firmware) {
    uint64_t total = 0;
    for (const FirmwareSegment& segment : firmware) {
        if (!segment.data.empty()) checkInsideFlash(segment.address, segment.data.size());
        total += segment.data.size();
    }
    m_target.resetAndHalt();
    uint64_t done = 0;
    report(FlashStep::Verify, 0, total);
    for (const FirmwareSegment& segment : firmware) {
        for (size_t i = 0; i < segment.data.size();) {
            const uint32_t address = segment.address + uint32_t(i);
            const uint32_t skip = address % 4;  // memory is read in whole words
            const size_t part = std::min<size_t>(kVerifyBlock - skip, segment.data.size() - i);
            std::vector<uint32_t> words((skip + part + 3) / 4);
            m_probe.readMemory(address - skip, words.data(), words.size());
            for (size_t k = 0; k < part; ++k) {
                const size_t at = skip + k;
                const uint8_t found = uint8_t(words[at / 4] >> (8 * (at % 4)));
                if (found == segment.data[i + k]) continue;
                char text[96];
                std::snprintf(text, sizeof(text), "the flash differs from the file at 0x%08X: 0x%02X instead of 0x%02X",
                              unsigned(address + k), found, segment.data[i + k]);
                throw ProbeError(ProbeError::Kind::Mismatch, text);
            }
            i += part;
            done += part;
            report(FlashStep::Verify, done, total);
        }
    }
}

}  // namespace native
