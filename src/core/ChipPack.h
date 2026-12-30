#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <memory>
#include <optional>

namespace native {
class ZipArchive;
}

// Chip data from the maker's CMSIS-Pack: which chips there are, where their flash and RAM lie, and
// which flash algorithm (.FLM) belongs to them.
struct PackMemory {
    QString name;
    quint32 start = 0;
    quint32 size = 0;
    bool nonVolatile = false;
    bool isDefault = false;
    bool isStartup = false;  // the chip starts its program from here
    QString processor;       // only for chips with several cores: the one that sees this memory

    quint64 end() const { return quint64(start) + size; }
};

struct PackAlgorithm {
    QString file;  // inside the pack
    quint32 start = 0;
    quint32 size = 0;
    bool isDefault = false;
    // RAM the maker wants the algorithm to use; size 0 when the pack does not say.
    quint32 ramStart = 0;
    quint32 ramSize = 0;
    QString processor;

    quint64 end() const { return quint64(start) + size; }
};

struct PackChip {
    QString name;            // for example "STM32F407VG"
    QStringList variants;    // full part numbers with the same data, for example "STM32F407VGTx"
    QString vendor;
    QString family;
    QStringList cores;       // "Cortex-M4"; several for multi-core chips
    QList<PackMemory> memories;
    QList<PackAlgorithm> algorithms;

    // The flash the program starts from. Null when the pack names no flash.
    const PackMemory* mainFlash() const;
    // The algorithm for the main flash. Null when the pack has none.
    const PackAlgorithm* flashAlgorithm() const;
    // Where the algorithm may be loaded. Null when the pack names no RAM.
    std::optional<PackMemory> algorithmRam() const;
};

class ChipPack {
public:
    // `path` is a .pack file, or the .pdsc file of a pack that is already unpacked. On failure
    // the result has no chips and `error` says why.
    static ChipPack open(const QString& path, QString* error = nullptr);
    // Reads only the description, without access to the files of the pack.
    static ChipPack fromDescription(const QByteArray& pdsc, QString* error = nullptr);

    QString vendor() const { return m_vendor; }
    QString name() const { return m_name; }
    QString version() const { return m_version; }
    const QList<PackChip>& chips() const { return m_chips; }
    // By chip name or part number, ignoring upper and lower case. Null when unknown.
    const PackChip* findChip(const QString& name) const;

    // A file of the pack, for example an algorithm. Empty on failure.
    QByteArray readFile(const QString& file, QString* error = nullptr) const;

private:
    QString m_vendor;
    QString m_name;
    QString m_version;
    QList<PackChip> m_chips;
    std::shared_ptr<native::ZipArchive> m_archive;  // for a .pack file
    QString m_archiveFolder;                        // where the .pdsc lies inside the archive
    QString m_folder;                               // for an unpacked pack
};
