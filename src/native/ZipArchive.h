#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace native {

// Reads files out of a .zip archive; a CMSIS-Pack (.pack) is one. Only what packs need: stored and
// deflated entries, no encryption, no ZIP64. Errors are thrown as std::runtime_error.
class ZipArchive {
public:
    explicit ZipArchive(const std::filesystem::path& file);

    // Names as they are in the archive, with '/' between folders.
    std::vector<std::string> names() const;
    bool contains(const std::string& name) const { return find(name) != nullptr; }
    // The unpacked content, checked against the checksum in the archive.
    std::vector<uint8_t> read(const std::string& name);

    // Unpacks "deflate" data (RFC 1951) that is known to have `size` bytes. Exposed for tests.
    static std::vector<uint8_t> inflate(const std::vector<uint8_t>& packed, size_t size);
    static uint32_t crc32(const std::vector<uint8_t>& data);

private:
    struct Entry {
        std::string name;
        uint16_t method = 0;
        uint32_t checksum = 0;
        uint32_t packedSize = 0;
        uint32_t size = 0;
        uint32_t headerOffset = 0;
        bool encrypted = false;
    };

    // Ignores upper and lower case, because packs are written on Windows.
    const Entry* find(const std::string& name) const;
    std::vector<uint8_t> readRaw(uint64_t offset, size_t size);

    std::ifstream m_file;
    uint64_t m_fileSize = 0;
    std::vector<Entry> m_entries;
};

}  // namespace native
