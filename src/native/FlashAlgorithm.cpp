#include "FlashAlgorithm.h"

#include <algorithm>
#include <map>
#include <stdexcept>

namespace native {
namespace {

[[noreturn]] void invalid(const std::string& why) {
    throw std::runtime_error("not a usable flash algorithm: " + why);
}

// The file is not trusted: every access is checked against its size.
class Reader {
public:
    explicit Reader(const std::vector<uint8_t>& data) : m_data(data) {}

    uint8_t u8(uint64_t offset) const {
        need(offset, 1);
        return m_data[size_t(offset)];
    }
    uint16_t u16(uint64_t offset) const { return uint16_t(u8(offset) | u8(offset + 1) << 8); }
    uint32_t u32(uint64_t offset) const { return uint32_t(u16(offset)) | uint32_t(u16(offset + 2)) << 16; }
    std::string text(uint64_t offset, size_t limit) const {
        std::string out;
        for (size_t i = 0; i < limit; ++i) {
            const char c = char(u8(offset + i));
            if (c == '\0') break;
            out.push_back(c);
        }
        return out;
    }
    void need(uint64_t offset, uint64_t size) const {
        if (offset + size > m_data.size()) invalid("the file is cut off");
    }

private:
    const std::vector<uint8_t>& m_data;
};

struct Section {
    std::string name;
    uint32_t type = 0;
    uint32_t address = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t link = 0;
};

constexpr uint32_t SHT_SYMTAB = 2;
constexpr uint32_t SHT_NOBITS = 8;  // variables that start as zero: they take no space in the file
constexpr uint16_t EM_ARM = 40;
constexpr uint32_t kMaximumCode = 256 * 1024;  // far more than any real algorithm
constexpr uint32_t kEndOfList = 0xFFFFFFFF;

std::vector<Section> readSections(const Reader& file) {
    if (file.u32(0) != 0x464C457F) invalid("no ELF file");
    if (file.u8(4) != 1 || file.u8(5) != 1 || file.u16(18) != EM_ARM) invalid("not made for a 32-bit ARM chip");

    const uint32_t table = file.u32(32);
    const uint32_t entrySize = file.u16(46);
    const uint32_t count = file.u16(48);
    const uint32_t namesIndex = file.u16(50);
    if (entrySize < 40 || namesIndex >= count) invalid("broken section table");

    const uint32_t names = file.u32(table + uint64_t(namesIndex) * entrySize + 16);
    std::vector<Section> sections;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t at = table + uint64_t(i) * entrySize;
        file.need(at, entrySize);
        Section s;
        s.name = file.text(uint64_t(names) + file.u32(at), 64);
        s.type = file.u32(at + 4);
        s.address = file.u32(at + 12);
        s.offset = file.u32(at + 16);
        s.size = file.u32(at + 20);
        s.link = file.u32(at + 24);
        sections.push_back(s);
    }
    return sections;
}

std::map<std::string, uint32_t> readSymbols(const Reader& file, const std::vector<Section>& sections) {
    std::map<std::string, uint32_t> symbols;
    for (const Section& s : sections) {
        if (s.type != SHT_SYMTAB || s.link >= sections.size()) continue;
        const uint32_t names = sections[s.link].offset;
        for (uint32_t at = 0; at + 16 <= s.size; at += 16) {
            const uint64_t entry = uint64_t(s.offset) + at;
            if (file.u16(entry + 14) == 0) continue;  // not defined in this file
            symbols[file.text(uint64_t(names) + file.u32(entry), 64)] = file.u32(entry + 4);
        }
    }
    return symbols;
}

}  // namespace

FlashAlgorithm FlashAlgorithm::fromFlm(const std::vector<uint8_t>& data) {
    const Reader file(data);
    const std::vector<Section> sections = readSections(file);
    const std::map<std::string, uint32_t> symbols = readSymbols(file, sections);

    FlashAlgorithm result;

    // The code and its variables, laid out as the linker did: PrgCode first, PrgData behind it.
    bool hasCode = false;
    uint32_t base = 0;
    for (const Section& s : sections) {
        if (s.name != "PrgCode" || s.size == 0) continue;
        if (!hasCode || s.address < base) base = s.address;
        hasCode = true;
    }
    if (!hasCode) invalid("no PrgCode section");
    bool hasData = false;
    for (const Section& s : sections) {
        const bool isData = s.name == "PrgData";
        if ((s.name != "PrgCode" && !isData) || s.size == 0) continue;
        if (s.address < base || s.size > kMaximumCode || s.address - base > kMaximumCode) invalid("strange memory layout");
        const uint32_t offset = s.address - base;
        if (result.code.size() < offset + s.size) result.code.resize(offset + s.size, 0);
        if (s.type != SHT_NOBITS) {
            file.need(s.offset, s.size);
            std::copy_n(data.begin() + s.offset, s.size, result.code.begin() + offset);
        }
        if (isData && (!hasData || offset < result.staticData)) {
            result.staticData = offset;
            hasData = true;
        }
    }
    if (!hasData) result.staticData = uint32_t(result.code.size());

    const auto function = [&](const char* name) -> std::optional<uint32_t> {
        const auto it = symbols.find(name);
        if (it == symbols.end()) return std::nullopt;
        const uint32_t offset = (it->second & ~1u) - base;  // bit 0 only says "Thumb code"
        if (offset >= result.code.size()) invalid(std::string("the function ") + name + " lies outside the code");
        return offset;
    };
    const auto required = [&](const char* name) {
        const std::optional<uint32_t> offset = function(name);
        if (!offset) invalid(std::string("the function ") + name + " is missing");
        return *offset;
    };
    result.init = required("Init");
    result.uninit = required("UnInit");
    result.eraseSector = required("EraseSector");
    result.programPage = required("ProgramPage");
    result.eraseChip = function("EraseChip");

    // The FlashDevice structure of ARM's FlashOS.h describes the flash.
    const auto device = symbols.find("FlashDevice");
    if (device == symbols.end()) invalid("no FlashDevice description");
    std::optional<uint64_t> at;
    for (const Section& s : sections) {
        if (s.name == "DevDscr" && s.type != SHT_NOBITS && device->second >= s.address && device->second < s.address + s.size) {
            at = uint64_t(s.offset) + (device->second - s.address);
        }
    }
    if (!at) invalid("no FlashDevice description");
    result.name = file.text(*at + 2, 128);
    result.flashStart = file.u32(*at + 132);
    result.flashSize = file.u32(*at + 136);
    result.pageSize = file.u32(*at + 140);
    result.emptyValue = file.u8(*at + 148);
    result.programTimeoutMs = file.u32(*at + 152);
    result.eraseTimeoutMs = file.u32(*at + 156);
    if (result.flashSize == 0 || result.flashSize > 0xFFFFFFFFu - result.flashStart) invalid("strange flash size");
    if (result.pageSize == 0 || result.pageSize % 4 != 0) invalid("strange page size");

    // The list names a sector size and the offset from which on it applies.
    struct Group { uint32_t size; uint32_t offset; };
    std::vector<Group> groups;
    for (int i = 0; i < 512; ++i) {
        const Group g{file.u32(*at + 160 + 8 * i), file.u32(*at + 164 + 8 * i)};
        if (g.size == kEndOfList && g.offset == kEndOfList) break;
        if (g.size == 0 || (groups.empty() ? g.offset != 0 : g.offset <= groups.back().offset)) invalid("broken sector list");
        groups.push_back(g);
    }
    if (groups.empty()) invalid("no sectors");
    for (size_t i = 0; i < groups.size(); ++i) {
        const uint32_t end = std::min(i + 1 < groups.size() ? groups[i + 1].offset : result.flashSize, result.flashSize);
        if (end > groups[i].offset && (end - groups[i].offset) / groups[i].size > 1000000) invalid("too many sectors");
        for (uint64_t offset = groups[i].offset; offset < end; offset += groups[i].size) {
            result.sectors.push_back({result.flashStart + uint32_t(offset), groups[i].size});
        }
    }
    return result;
}

void FlashAlgorithm::restrictTo(uint32_t start, uint32_t size) {
    const uint64_t end = uint64_t(start) + size;
    sectors.erase(std::remove_if(sectors.begin(), sectors.end(), [&](const Sector& s) {
        return s.address < start || uint64_t(s.address) + s.size > end;
    }), sectors.end());
    if (sectors.empty()) invalid("it is made for another flash area");
    flashStart = sectors.front().address;
    flashSize = sectors.back().address + sectors.back().size - flashStart;
}

std::vector<FlashAlgorithm::Sector> FlashAlgorithm::sectorsIn(uint32_t start, uint32_t size) const {
    std::vector<Sector> found;
    const uint64_t end = uint64_t(start) + size;
    for (const Sector& s : sectors) {
        if (s.address < end && uint64_t(s.address) + s.size > start) found.push_back(s);
    }
    return found;
}

}  // namespace native
