#include "ChipPack.h"
#include "native/ZipArchive.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QXmlStreamReader>
#include <algorithm>
#include <stdexcept>

namespace {

quint32 number(const QString& text) {
    bool ok = false;
    const quint32 value = text.trimmed().toUInt(&ok, 0);  // understands 0x...
    return ok ? value : 0;
}

bool flag(const QString& text) {
    const QString t = text.trimmed();
    return t == "1" || t.compare("true", Qt::CaseInsensitive) == 0;
}

QString attribute(const QXmlStreamAttributes& attributes, const char* name) {
    return attributes.value(QLatin1String(name)).toString().trimmed();
}

struct Core {
    QString processor;
    QString name;
};

// What a family, sub-family, device or variant says. Each level starts with a copy of the level
// above it and adds to it or replaces parts of it.
struct Level {
    QString element;
    PackChip chip;
    QList<Core> cores;
    bool ownData = false;  // this level itself names memories or algorithms
};

void addCore(Level& level, const QXmlStreamAttributes& a) {
    const QString core = attribute(a, "Dcore");
    if (core.isEmpty()) return;  // only adds details, such as the clock
    const QString processor = attribute(a, "Pname");
    for (Core& c : level.cores) {
        if (c.processor == processor) {
            c.name = core;
            return;
        }
    }
    level.cores.append({processor, core});
}

void addMemory(Level& level, const QXmlStreamAttributes& a) {
    PackMemory m;
    // Old packs: id="IROM1" or "IRAM1". New packs: a free name and the access rights.
    const QString id = attribute(a, "id");
    const QString access = attribute(a, "access");
    m.name = id.isEmpty() ? attribute(a, "name") : id;
    m.start = number(attribute(a, "start"));
    m.size = number(attribute(a, "size"));
    m.isDefault = flag(attribute(a, "default"));
    m.isStartup = flag(attribute(a, "startup"));
    m.processor = attribute(a, "Pname");
    if (access.contains('p')) return;                  // registers of peripherals, no memory
    if (!attribute(a, "alias").isEmpty()) return;      // the same memory at a second address
    if (m.size == 0) return;
    m.nonVolatile = access.isEmpty() ? m.name.startsWith("IROM", Qt::CaseInsensitive) : !access.contains('w');

    level.ownData = true;
    for (PackMemory& known : level.chip.memories) {
        if (known.name == m.name && known.processor == m.processor) {
            known = m;
            return;
        }
    }
    level.chip.memories.append(m);
}

void addAlgorithm(Level& level, const QXmlStreamAttributes& a) {
    // Algorithms for other tools have another file format.
    const QString style = attribute(a, "style");
    if (!style.isEmpty() && style.compare("Keil", Qt::CaseInsensitive) != 0 && style.compare("CMSIS", Qt::CaseInsensitive) != 0) return;
    PackAlgorithm algorithm;
    algorithm.file = attribute(a, "name").replace('\\', '/');
    algorithm.start = number(attribute(a, "start"));
    algorithm.size = number(attribute(a, "size"));
    algorithm.isDefault = flag(attribute(a, "default"));
    algorithm.ramStart = number(attribute(a, "RAMstart"));
    algorithm.ramSize = number(attribute(a, "RAMsize"));
    algorithm.processor = attribute(a, "Pname");
    if (!algorithm.file.endsWith(".FLM", Qt::CaseInsensitive) || algorithm.size == 0) return;

    level.ownData = true;
    for (PackAlgorithm& known : level.chip.algorithms) {
        if (known.file == algorithm.file && known.start == algorithm.start && known.processor == algorithm.processor) {
            known = algorithm;
            return;
        }
    }
    level.chip.algorithms.append(algorithm);
}

PackChip finished(const Level& level) {
    PackChip chip = level.chip;
    for (const Core& core : level.cores) chip.cores.append(core.name);
    // Some packs give flash the right to be written: what has a flash algorithm is flash.
    for (PackMemory& m : chip.memories) {
        for (const PackAlgorithm& a : chip.algorithms) {
            if (a.start <= m.start && m.start < a.end() && !m.name.startsWith("IRAM", Qt::CaseInsensitive)) m.nonVolatile = true;
        }
    }
    return chip;
}

// Whether two chips or parts of a chip belong to the same core.
bool sameProcessor(const QString& a, const QString& b) {
    return a.isEmpty() || b.isEmpty() || a == b;
}

}  // namespace

const PackMemory* PackChip::mainFlash() const {
    const PackMemory* best = nullptr;
    const auto rank = [](const PackMemory& m) { return (m.isStartup ? 2 : 0) + (m.isDefault ? 1 : 0); };
    for (const PackMemory& m : memories) {
        if (m.nonVolatile && (!best || rank(m) > rank(*best))) best = &m;
    }
    return best;
}

const PackAlgorithm* PackChip::flashAlgorithm() const {
    const PackMemory* flash = mainFlash();
    if (!flash) return nullptr;
    const PackAlgorithm* best = nullptr;
    for (const PackAlgorithm& a : algorithms) {
        if (a.start > flash->start || a.end() <= flash->start || !sameProcessor(a.processor, flash->processor)) continue;
        if (!best || (a.isDefault && !best->isDefault)) best = &a;
    }
    return best;
}

std::optional<PackMemory> PackChip::algorithmRam() const {
    const PackAlgorithm* algorithm = flashAlgorithm();
    if (algorithm && algorithm->ramSize != 0) {
        PackMemory ram;
        ram.name = "algorithm RAM";
        ram.start = algorithm->ramStart;
        ram.size = algorithm->ramSize;
        return ram;
    }
    const PackMemory* best = nullptr;
    for (const PackMemory& m : memories) {
        if (m.nonVolatile || (algorithm && !sameProcessor(m.processor, algorithm->processor))) continue;
        if (!best || (m.isDefault && !best->isDefault) || (m.isDefault == best->isDefault && m.size > best->size)) best = &m;
    }
    return best ? std::optional<PackMemory>(*best) : std::nullopt;
}

ChipPack ChipPack::fromDescription(const QByteArray& pdsc, QString* error) {
    ChipPack pack;
    QXmlStreamReader xml(pdsc);
    QList<Level> levels;
    QStringList path;
    const auto isLevel = [](const QString& e) { return e == "family" || e == "subFamily" || e == "device" || e == "variant"; };

    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            const QString element = xml.name().toString();
            const QXmlStreamAttributes a = xml.attributes();
            path.append(element);
            if (path.size() == 2 && element == "vendor") {
                pack.m_vendor = xml.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                path.removeLast();
            } else if (path.size() == 2 && element == "name") {
                pack.m_name = xml.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
                path.removeLast();
            } else if (element == "release" && pack.m_version.isEmpty()) {
                pack.m_version = attribute(a, "version");  // the newest is the first
            } else if (path.value(1) == "devices" && isLevel(element)) {
                Level level;
                if (!levels.isEmpty()) level = levels.last();
                level.element = element;
                level.ownData = false;
                if (element == "family") {
                    level.chip.family = attribute(a, "Dfamily");
                    level.chip.vendor = attribute(a, "Dvendor").section(':', 0, 0);  // without the vendor number
                } else if (element == "device") {
                    level.chip.name = attribute(a, "Dname");
                } else if (element == "variant") {
                    level.chip.name = attribute(a, "Dvariant");
                }
                levels.append(level);
            } else if (!levels.isEmpty() && path.value(path.size() - 2) == levels.last().element) {
                if (element == "processor") addCore(levels.last(), a);
                else if (element == "memory") addMemory(levels.last(), a);
                else if (element == "algorithm") addAlgorithm(levels.last(), a);
            }
        } else if (xml.isEndElement()) {
            const QString element = path.isEmpty() ? QString() : path.takeLast();
            if (levels.isEmpty() || element != levels.last().element || path.value(1) != "devices") continue;
            const Level level = levels.takeLast();
            if (element == "device" && !level.chip.name.isEmpty()) {
                pack.m_chips.append(finished(level));
            } else if (element == "variant" && !level.chip.name.isEmpty() && !levels.isEmpty()) {
                // Most variants only differ in the package. One with its own memory is its own chip.
                if (level.ownData) pack.m_chips.append(finished(level));
                else levels.last().chip.variants.append(level.chip.name);
            }
        }
    }
    if (xml.hasError()) {
        if (error) *error = QString("The pack description is damaged (line %1): %2").arg(xml.lineNumber()).arg(xml.errorString());
        return {};
    }
    if (pack.m_chips.isEmpty() && error) *error = "This pack describes no chips.";
    return pack;
}

ChipPack ChipPack::open(const QString& path, QString* error) {
    const auto fail = [&](const QString& text) {
        if (error) *error = text;
        return ChipPack();
    };

    if (path.endsWith(".pdsc", Qt::CaseInsensitive)) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return fail(QString("Cannot open %1: %2").arg(path, file.errorString()));
        ChipPack pack = fromDescription(file.readAll(), error);
        pack.m_folder = QFileInfo(path).absolutePath();
        return pack;
    }

    try {
#ifdef Q_OS_WIN
        const std::filesystem::path file(path.toStdWString());
#else
        const std::filesystem::path file(QFile::encodeName(path).toStdString());
#endif
        auto archive = std::make_shared<native::ZipArchive>(file);
        // The description lies at the top; some makers put everything into one folder.
        QString description;
        for (const std::string& entry : archive->names()) {
            const QString name = QString::fromStdString(entry);
            if (!name.endsWith(".pdsc", Qt::CaseInsensitive)) continue;
            if (description.isEmpty() || name.count('/') < description.count('/')) description = name;
        }
        if (description.isEmpty()) return fail(QString("%1 is not a CMSIS-Pack: it has no .pdsc file.").arg(path));
        const std::vector<uint8_t> data = archive->read(description.toStdString());
        ChipPack pack = fromDescription(QByteArray(reinterpret_cast<const char*>(data.data()), qsizetype(data.size())), error);
        pack.m_archive = archive;
        pack.m_archiveFolder = description.contains('/') ? description.section('/', 0, -2) + '/' : QString();
        return pack;
    } catch (const std::exception& e) {
        return fail(QString("Cannot read %1: %2").arg(path, QString::fromUtf8(e.what())));
    }
}

const PackChip* ChipPack::findChip(const QString& name) const {
    const QString wanted = name.trimmed();
    for (const PackChip& chip : m_chips) {
        if (chip.name.compare(wanted, Qt::CaseInsensitive) == 0) return &chip;
    }
    for (const PackChip& chip : m_chips) {
        if (chip.variants.contains(wanted, Qt::CaseInsensitive)) return &chip;
    }
    return nullptr;
}

QByteArray ChipPack::readFile(const QString& file, QString* error) const {
    if (m_archive) {
        try {
            const std::vector<uint8_t> data = m_archive->read((m_archiveFolder + file).toStdString());
            return QByteArray(reinterpret_cast<const char*>(data.data()), qsizetype(data.size()));
        } catch (const std::exception& e) {
            if (error) *error = QString::fromUtf8(e.what());
            return {};
        }
    }
    // Never leave the folder of the pack, whatever the description says.
    const QString relative = QDir::cleanPath(file);
    if (m_folder.isEmpty() || QDir::isAbsolutePath(relative) || relative.startsWith("..")) {
        if (error) *error = QString("The pack has no file %1.").arg(file);
        return {};
    }
    QFile f(QDir(m_folder).filePath(relative));
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QString("Cannot open %1: %2").arg(f.fileName(), f.errorString());
        return {};
    }
    return f.readAll();
}
