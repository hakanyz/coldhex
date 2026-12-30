#pragma once

#include "FirmwareTarget.h"
#include <QString>
#include <QByteArray>
#include <QList>
#include <cstdint>

// Bytes that follow each other without a gap.
struct HexSegment {
    uint32_t address = 0;
    QByteArray data;
};

struct HexParseResult {
    bool success = false;
    uint32_t baseAddress = 0;
    uint32_t size = 0;
    QByteArray data;  // from baseAddress on, gaps filled with 0xFF; empty when larger than 16 MiB
    QList<HexSegment> segments;  // the same without the gaps, by address
    QString errorMessage;
};

class HexParser {
public:
    static FileFormat detectFormat(const QString& filePath);
    static HexParseResult analyzeHexFile(const QString& filePath, bool extractData = true);
    static HexParseResult analyzeBinFile(const QString& filePath, uint32_t baseAddress = 0x08000000);

    // 32-bit little-endian ELF (Cortex-M): the loadable segments, placed at their load addresses.
    static HexParseResult analyzeElfFile(const QString& filePath, bool extractData = true);
    static HexParseResult parseElf(const QByteArray& file, bool extractData = true);
};
