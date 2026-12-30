#include "ZipArchive.h"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace native {
namespace {

constexpr uint32_t kEndOfDirectory = 0x06054B50;
constexpr uint32_t kDirectoryEntry = 0x02014B50;
constexpr uint32_t kLocalHeader = 0x04034B50;
constexpr size_t kMaximumFile = 256u * 1024 * 1024;

uint16_t u16(const std::vector<uint8_t>& data, size_t at) {
    return uint16_t(data.at(at) | data.at(at + 1) << 8);
}

uint32_t u32(const std::vector<uint8_t>& data, size_t at) {
    return uint32_t(u16(data, at)) | uint32_t(u16(data, at + 2)) << 16;
}

[[noreturn]] void damaged(const char* what) {
    throw std::runtime_error(std::string("damaged archive: ") + what);
}

// Reads the bits of deflate data, lowest bit of each byte first.
class BitReader {
public:
    explicit BitReader(const std::vector<uint8_t>& data) : m_data(data) {}

    uint32_t bits(int count) {
        while (m_available < count) {
            if (m_position >= m_data.size()) damaged("the data ends too early");
            m_buffer |= uint32_t(m_data[m_position++]) << m_available;
            m_available += 8;
        }
        const uint32_t value = m_buffer & ((1u << count) - 1);
        m_buffer >>= count;
        m_available -= count;
        return value;
    }
    void skipToByte() {
        m_buffer = 0;  // fewer than 8 bits are left, all from the current byte
        m_available = 0;
    }

private:
    const std::vector<uint8_t>& m_data;
    size_t m_position = 0;
    uint32_t m_buffer = 0;
    int m_available = 0;
};

// A Huffman code given by the length of the code of every symbol.
class HuffmanCode {
public:
    static constexpr int kMaximumLength = 15;

    explicit HuffmanCode(const std::vector<uint8_t>& lengths) : m_symbols(lengths.size()) {
        for (uint8_t length : lengths) ++m_count[length];
        m_count[0] = 0;
        int left = 1;
        for (int length = 1; length <= kMaximumLength; ++length) {
            left = left * 2 - m_count[size_t(length)];
            if (left < 0) damaged("impossible Huffman code");
        }
        std::array<int, kMaximumLength + 2> start{};
        for (size_t length = 1; length <= kMaximumLength; ++length) start[length + 1] = start[length] + m_count[length];
        for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            if (lengths[symbol] != 0) m_symbols[size_t(start[lengths[symbol]]++)] = uint16_t(symbol);
        }
    }

    int decode(BitReader& in) const {
        int code = 0;   // the bits so far
        int first = 0;  // the first code of this length
        int index = 0;  // and where its symbol stands
        for (size_t length = 1; length <= kMaximumLength; ++length) {
            code |= int(in.bits(1));
            const int count = m_count[length];
            if (code - first < count) return m_symbols[size_t(index + code - first)];
            index += count;
            first = (first + count) * 2;
            code *= 2;
        }
        damaged("unknown Huffman code");
    }

private:
    std::array<int, 256> m_count{};
    std::vector<uint16_t> m_symbols;
};

// Lengths and distances: a symbol stands for a base value plus some extra bits.
constexpr uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistanceBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void unpackBlock(BitReader& in, const HuffmanCode& literals, const HuffmanCode& distances, std::vector<uint8_t>& out,
                 size_t limit) {
    for (;;) {
        const int symbol = literals.decode(in);
        if (symbol < 256) {
            if (out.size() >= limit) damaged("more data than announced");
            out.push_back(uint8_t(symbol));
            continue;
        }
        if (symbol == 256) return;
        if (symbol > 285) damaged("unknown length");
        const size_t lengthIndex = size_t(symbol - 257);
        const size_t length = kLengthBase[lengthIndex] + in.bits(kLengthExtra[lengthIndex]);
        const int distanceSymbol = distances.decode(in);
        if (distanceSymbol > 29) damaged("unknown distance");
        const size_t distance = kDistanceBase[distanceSymbol] + in.bits(kDistanceExtra[distanceSymbol]);
        if (distance > out.size()) damaged("reference before the start");
        if (length > limit - out.size()) damaged("more data than announced");
        // Byte by byte: the source may overlap what is being written.
        for (size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
    }
}

void unpackDynamicBlock(BitReader& in, std::vector<uint8_t>& out, size_t limit) {
    static constexpr uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const size_t literalCount = in.bits(5) + 257;
    const size_t distanceCount = in.bits(5) + 1;
    const size_t codeCount = in.bits(4) + 4;
    std::vector<uint8_t> codeLengths(19, 0);
    for (size_t i = 0; i < codeCount; ++i) codeLengths[order[i]] = uint8_t(in.bits(3));
    const HuffmanCode codes(codeLengths);

    std::vector<uint8_t> lengths;
    while (lengths.size() < literalCount + distanceCount) {
        const int symbol = codes.decode(in);
        if (symbol < 16) {
            lengths.push_back(uint8_t(symbol));
            continue;
        }
        uint8_t value = 0;
        size_t repeat = 0;
        if (symbol == 16) {
            if (lengths.empty()) damaged("nothing to repeat");
            value = lengths.back();
            repeat = 3 + in.bits(2);
        } else {
            repeat = symbol == 17 ? 3 + in.bits(3) : 11 + in.bits(7);
        }
        lengths.insert(lengths.end(), repeat, value);
    }
    if (lengths.size() > literalCount + distanceCount) damaged("too many code lengths");
    const auto border = lengths.begin() + std::ptrdiff_t(literalCount);
    unpackBlock(in, HuffmanCode({lengths.begin(), border}), HuffmanCode({border, lengths.end()}), out, limit);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](char c) {
        if (c == '\\') return '/';
        return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c;
    });
    return text;
}

}  // namespace

std::vector<uint8_t> ZipArchive::inflate(const std::vector<uint8_t>& packed, size_t size) {
    std::vector<uint8_t> out;
    // Not `size`: it comes from the file and could be a lie.
    out.reserve(std::min(size, packed.size() * 4 + 1024));
    BitReader in(packed);
    bool last = false;
    while (!last) {
        last = in.bits(1) != 0;
        switch (in.bits(2)) {
        case 0: {
            in.skipToByte();
            const uint32_t length = in.bits(16);
            if ((in.bits(16) ^ 0xFFFF) != length) damaged("wrong length of a stored block");
            if (length > size - out.size()) damaged("more data than announced");
            for (uint32_t i = 0; i < length; ++i) out.push_back(uint8_t(in.bits(8)));
            break;
        }
        case 1: {
            std::vector<uint8_t> literals(288, 8);
            std::fill(literals.begin() + 144, literals.begin() + 256, uint8_t(9));
            std::fill(literals.begin() + 256, literals.begin() + 280, uint8_t(7));
            unpackBlock(in, HuffmanCode(literals), HuffmanCode(std::vector<uint8_t>(30, 5)), out, size);
            break;
        }
        case 2: unpackDynamicBlock(in, out, size); break;
        default: damaged("unknown block type");
        }
    }
    if (out.size() != size) damaged("less data than announced");
    return out;
}

uint32_t ZipArchive::crc32(const std::vector<uint8_t>& data) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ ((value & 1) ? 0xEDB88320u : 0u);
            t[i] = value;
        }
        return t;
    }();
    uint32_t sum = 0xFFFFFFFF;
    for (uint8_t byte : data) sum = (sum >> 8) ^ table[(sum ^ byte) & 0xFF];
    return ~sum;
}

ZipArchive::ZipArchive(const std::filesystem::path& file) : m_file(file, std::ios::binary) {
    if (!m_file) throw std::runtime_error("cannot open the file");
    m_file.seekg(0, std::ios::end);
    m_fileSize = uint64_t(m_file.tellg());

    // The directory is at the end, followed by a record that may carry a comment of up to 64 KiB.
    const size_t tailSize = size_t(std::min<uint64_t>(m_fileSize, 22 + 65535));
    const std::vector<uint8_t> tail = readRaw(m_fileSize - tailSize, tailSize);
    size_t at = tailSize;
    for (size_t i = tailSize < 22 ? 0 : tailSize - 21; i-- > 0;) {
        if (u32(tail, i) == kEndOfDirectory) {
            at = i;
            break;
        }
    }
    if (at == tailSize) throw std::runtime_error("not a ZIP archive");
    const size_t count = u16(tail, at + 10);
    const uint32_t size = u32(tail, at + 12);
    const uint32_t offset = u32(tail, at + 16);
    if (count == 0xFFFF || offset == 0xFFFFFFFF) throw std::runtime_error("very large archives (ZIP64) are not supported");

    const std::vector<uint8_t> directory = readRaw(offset, size);
    size_t position = 0;
    for (size_t i = 0; i < count; ++i) {
        if (position + 46 > directory.size() || u32(directory, position) != kDirectoryEntry) damaged("broken directory");
        Entry entry;
        entry.encrypted = (u16(directory, position + 8) & 1) != 0;
        entry.method = u16(directory, position + 10);
        entry.checksum = u32(directory, position + 16);
        entry.packedSize = u32(directory, position + 20);
        entry.size = u32(directory, position + 24);
        const size_t nameSize = u16(directory, position + 28);
        entry.headerOffset = u32(directory, position + 42);
        if (position + 46 + nameSize > directory.size()) damaged("broken directory");
        entry.name.assign(directory.begin() + std::ptrdiff_t(position + 46),
                          directory.begin() + std::ptrdiff_t(position + 46 + nameSize));
        std::replace(entry.name.begin(), entry.name.end(), '\\', '/');
        position += 46 + nameSize + u16(directory, position + 30) + u16(directory, position + 32);
        m_entries.push_back(std::move(entry));
    }
}

std::vector<uint8_t> ZipArchive::readRaw(uint64_t offset, size_t size) {
    if (offset > m_fileSize || size > m_fileSize - offset) damaged("the file is cut off");
    std::vector<uint8_t> data(size);
    m_file.clear();
    m_file.seekg(std::streamoff(offset));
    m_file.read(reinterpret_cast<char*>(data.data()), std::streamsize(size));
    if (size_t(m_file.gcount()) != size) throw std::runtime_error("the file cannot be read");
    return data;
}

std::vector<std::string> ZipArchive::names() const {
    std::vector<std::string> result;
    for (const Entry& entry : m_entries) result.push_back(entry.name);
    return result;
}

const ZipArchive::Entry* ZipArchive::find(const std::string& name) const {
    const std::string wanted = lower(name);
    for (const Entry& entry : m_entries) {
        if (lower(entry.name) == wanted) return &entry;
    }
    return nullptr;
}

std::vector<uint8_t> ZipArchive::read(const std::string& name) {
    const Entry* entry = find(name);
    if (!entry) throw std::runtime_error("the archive has no file " + name);
    if (entry->encrypted) throw std::runtime_error("the archive is protected with a password");
    if (entry->size > kMaximumFile) throw std::runtime_error("the file " + name + " is too large");

    const std::vector<uint8_t> header = readRaw(entry->headerOffset, 30);
    if (u32(header, 0) != kLocalHeader) damaged("broken file header");
    const uint64_t start = uint64_t(entry->headerOffset) + 30 + u16(header, 26) + u16(header, 28);
    std::vector<uint8_t> data = readRaw(start, entry->packedSize);
    if (entry->method == 8) {
        data = inflate(data, entry->size);
    } else if (entry->method != 0) {
        throw std::runtime_error("the archive uses an unknown compression");
    }
    if (data.size() != entry->size || crc32(data) != entry->checksum) damaged("wrong checksum");
    return data;
}

}  // namespace native
