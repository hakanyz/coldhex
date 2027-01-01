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
    // The debug access port of the main core: a number for the older kind (ADIv5), an address for
    // the newer one (ADIv6). The one that is not used is -1 or 0.
    int accessPort = 0;
    quint32 portAddress = 0;
    QString core;  // type of the main core, for example "armv7em"
    QList<Region> regions;
    QList<Algorithm> algorithms;

    // The regions with neighbouring flash banks joined, so that a program may span both.
    QList<Region> joinedRegions() const;
    // The flash for the program: the largest one inside the chip (below 0x20000000).
    const Region* mainFlash() const;
    // The algorithm that writes to this address, limited to flash the chip really has. Empty when
    // there is none.
    std::optional<native::FlashAlgorithm> algorithmFor(quint32 address) const;
    // RAM the algorithm can run in.
    std::optional<native::RamArea> ramFor(const native::FlashAlgorithm& algorithm) const;

    // Reads a chip out of a chip description (YAML, the format of probe-rs). `name` is a chip or a part number.
    static std::optional<DatabaseChip> fromYaml(const QString& yaml, const QString& name, QString* error = nullptr);
};

// The chip descriptions that are built into the program (resources/targets and resources/chips).
class ChipDatabase {
public:
    explicit ChipDatabase(const QStringList& folders) : m_folders(folders) {}

    // `descriptionFile` is the user's own YAML file, or empty for a built-in chip.
    std::optional<DatabaseChip> find(const QString& name, const QString& descriptionFile, QString* error = nullptr);
    int chipCount();

    struct Entry {
        QString family;
        QString name;
        QString core;
        int accessPort = -1;
        quint32 portAddress = 0;
    };
    // The built-in chips the engine can work with (those with a Cortex-M core), by family.
    const QList<Entry>& chips();

    // The chip names and part numbers in a description, without reading the rest of it.
    static QStringList namesIn(const QString& yaml);

private:
    struct Outline {
        QString name;
        QStringList partNumbers;
        QString core;
        int accessPort = -1;
        quint32 portAddress = 0;
    };
    static QList<Outline> outlineOf(const QString& yaml, QString* family = nullptr);
    void buildIndex();

    QStringList m_folders;
    QHash<QString, QString> m_files;  // lower-case name -> file
    QList<Entry> m_chips;
};
