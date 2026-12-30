#pragma once

#include "native/FlashAlgorithm.h"
#include "native/FlashProgrammer.h"
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

// Everything ColdHex's own engine has to know about a chip to write its flash.
struct DatabaseChip {
    struct Region {
        quint32 start = 0;
        quint32 size = 0;
        bool nonVolatile = false;
        bool executable = true;

        quint64 end() const { return quint64(start) + size; }
    };
    struct Algorithm {
        QString name;
        bool isDefault = false;
        native::FlashAlgorithm data;
    };

    QString name;
    QString family;
    // The debug access port of the main core. The engine can only use port 0 of the older kind
    // (ADIv5); -1 stands for the newer kind (ADIv6).
    int accessPort = 0;
    QList<Region> regions;
    QList<Algorithm> algorithms;

    // The largest flash: the one for the program.
    const Region* mainFlash() const;
    // The algorithm that writes to this address, limited to flash the chip really has. Empty when
    // there is none.
    std::optional<native::FlashAlgorithm> algorithmFor(quint32 address) const;
    // RAM the algorithm can run in.
    std::optional<native::RamArea> ramFor(const native::FlashAlgorithm& algorithm) const;

    // Reads a chip out of a probe-rs target description (YAML). `name` is a chip or a part number.
    static std::optional<DatabaseChip> fromYaml(const QString& yaml, const QString& name, QString* error = nullptr);
};

// The chip descriptions that are built into the program (resources/targets and resources/chips).
class ChipDatabase {
public:
    explicit ChipDatabase(const QStringList& folders) : m_folders(folders) {}

    // `descriptionFile` is the user's own YAML file, or empty for a built-in chip.
    std::optional<DatabaseChip> find(const QString& name, const QString& descriptionFile, QString* error = nullptr);
    int chipCount();

    // The chip names and part numbers in a description, without reading the rest of it.
    static QStringList namesIn(const QString& yaml);

private:
    void buildIndex();

    QStringList m_folders;
    QHash<QString, QString> m_files;  // lower-case name -> file
};
