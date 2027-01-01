#include "ChipDatabase.h"
#include "YamlNode.h"
#include <QDir>
#include <QFile>
#include <algorithm>
#include <stdexcept>

namespace {

bool isCortexM(const QString& type) {
    return type.startsWith("armv6m") || type.startsWith("armv7m") || type.startsWith("armv7em") || type.startsWith("armv8m");
}

bool containsText(const YamlNode& list, const QString& text) {
    return std::any_of(list.list.begin(), list.list.end(), [&](const YamlNode& n) { return n.text == text; });
}

std::optional<uint32_t> entryPoint(const YamlNode& node) {
    if (!node.isNumber()) return std::nullopt;
    return uint32_t(node.number()) & ~1u;  // bit 0 only says "Thumb code"
}

// Throws std::runtime_error when the description is not usable.
native::FlashAlgorithm readAlgorithm(const YamlNode& node) {
    native::FlashAlgorithm a;
    a.name = node["description"].text.trimmed().toStdString();
    if (a.name.empty()) a.name = node["name"].text.toStdString();
    const QByteArray code = QByteArray::fromBase64(node["instructions"].text.toLatin1());
    a.code.assign(code.begin(), code.end());
    if (node["big_endian"].boolean(false) || node["transfer_encoding"].text == "miniz") {
        throw std::runtime_error("this kind of flash algorithm is not supported");
    }
    if (node["load_address"].isNumber()) a.loadAddress = uint32_t(node["load_address"].number());
    a.stackSize = uint32_t(node["stack_size"].number());
    a.staticData = uint32_t(node["data_section_offset"].number());
    a.init = entryPoint(node["pc_init"]);
    a.uninit = entryPoint(node["pc_uninit"]);
    a.eraseChip = entryPoint(node["pc_erase_all"]);
    const std::optional<uint32_t> eraseSector = entryPoint(node["pc_erase_sector"]);
    const std::optional<uint32_t> programPage = entryPoint(node["pc_program_page"]);
    if (a.code.empty() || !eraseSector || !programPage) throw std::runtime_error("the flash algorithm is not complete");
    a.eraseSector = *eraseSector;
    a.programPage = *programPage;

    const YamlNode& flash = node["flash_properties"];
    const quint64 start = flash["address_range"]["start"].number();
    const quint64 end = flash["address_range"]["end"].number();
    if (end <= start || end > 0xFFFFFFFFull) throw std::runtime_error("the flash algorithm names no usable flash area");
    a.flashStart = uint32_t(start);
    a.flashSize = uint32_t(end - start);
    a.pageSize = uint32_t(flash["page_size"].number());
    a.emptyValue = uint8_t(flash["erased_byte_value"].number(0xFF));
    a.programTimeoutMs = uint32_t(flash["program_page_timeout"].number());
    a.eraseTimeoutMs = uint32_t(flash["erase_sector_timeout"].number());
    std::vector<native::FlashAlgorithm::SectorGroup> groups;
    for (const YamlNode& s : flash["sectors"].list) groups.push_back({uint32_t(s["size"].number()), uint32_t(s["address"].number())});
    a.setSectors(groups);
    return a;
}

}  // namespace

QList<DatabaseChip::Region> DatabaseChip::joinedRegions() const {
    QList<Region> joined;
    for (const Region& r : regions) {
        Region* before = nullptr;
        for (Region& j : joined) {
            if (r.nonVolatile && j.nonVolatile && j.end() == r.start) before = &j;
        }
        if (before) before->size += r.size;
        else joined.append(r);
    }
    return joined;
}

const DatabaseChip::Region* DatabaseChip::mainFlash() const {
    const Region* best = nullptr;
    const auto isInternal = [](const Region& r) { return r.start < 0x20000000; };
    for (const Region& r : regions) {
        if (!r.nonVolatile) continue;
        if (!best || (isInternal(r) && !isInternal(*best)) || (isInternal(r) == isInternal(*best) && r.size > best->size)) best = &r;
    }
    return best;
}

std::optional<native::FlashAlgorithm> DatabaseChip::algorithmFor(quint32 address) const {
    const Algorithm* best = nullptr;
    for (const Algorithm& a : algorithms) {
        if (address < a.data.flashStart || address - a.data.flashStart >= a.data.flashSize) continue;
        if (!best || (a.isDefault && !best->isDefault)) best = &a;
    }
    if (!best) return std::nullopt;

    // Flash banks that follow each other are one flash for the algorithm.
    quint64 start = 0, end = 0;
    for (const Region& r : regions) {
        if (r.nonVolatile && r.start <= address && address < r.end()) {
            start = r.start;
            end = r.end();
        }
    }
    if (end == 0) return std::nullopt;
    for (bool grown = true; grown;) {
        grown = false;
        for (const Region& r : regions) {
            if (!r.nonVolatile) continue;
            if (r.start <= end && r.end() > end) { end = r.end(); grown = true; }
            if (r.end() >= start && r.start < start) { start = r.start; grown = true; }
        }
    }
    native::FlashAlgorithm result = best->data;
    try {
        result.restrictTo(quint32(start), quint32(std::min<quint64>(end - start, 0xFFFFFFFFull)));
    } catch (const std::runtime_error&) {
        return std::nullopt;
    }
    return result;
}

std::optional<native::RamArea> DatabaseChip::ramFor(const native::FlashAlgorithm& algorithm) const {
    QList<Region> areas;
    for (const Region& r : regions) {
        if (!r.nonVolatile && r.executable) areas.append(r);
    }
    std::sort(areas.begin(), areas.end(), [](const Region& a, const Region& b) { return a.start < b.start; });
    for (int i = 0; i + 1 < areas.size();) {
        if (areas[i + 1].start <= areas[i].end()) {
            areas[i].size = quint32(std::max(areas[i].end(), areas[i + 1].end()) - areas[i].start);
            areas.removeAt(i + 1);
        } else {
            ++i;
        }
    }
    const Region* best = nullptr;
    for (const Region& r : areas) {
        if (algorithm.loadAddress && (*algorithm.loadAddress < r.start || *algorithm.loadAddress >= r.end())) continue;
        if (!best || r.size > best->size) best = &r;
    }
    if (!best) return std::nullopt;
    return native::RamArea{best->start, best->size};
}

std::optional<DatabaseChip> DatabaseChip::fromYaml(const QString& yaml, const QString& name, QString* error) {
    const auto fail = [&](const QString& text) -> std::optional<DatabaseChip> {
        if (error) *error = text;
        return std::nullopt;
    };
    QString problem;
    const YamlNode root = YamlNode::parse(yaml, &problem);
    if (!problem.isEmpty()) return fail(QString("The chip description is damaged (%1).").arg(problem));

    const YamlNode* variant = nullptr;
    for (const YamlNode& v : root["variants"].list) {
        if (v["name"].text.compare(name, Qt::CaseInsensitive) == 0) variant = &v;
    }
    for (const YamlNode& v : root["variants"].list) {
        for (const YamlNode& p : v["package_variants"].list) {
            if (!variant && p.text.compare(name, Qt::CaseInsensitive) == 0) variant = &v;
        }
    }
    if (!variant) return fail(QString("The chip description does not contain %1.").arg(name));

    DatabaseChip chip;
    chip.name = (*variant)["name"].text;
    chip.family = root["name"].text;

    // The first core is the main one; it runs the flash algorithm.
    const YamlNode core = (*variant)["cores"].list.value(0);
    if (!isCortexM(core["type"].text)) return fail(QString("%1 has no Cortex-M core.").arg(chip.name));
    chip.core = core["type"].text;
    const QString coreName = core["name"].text;
    const YamlNode& port = core["core_access_options"]["ap"];
    chip.accessPort = port.tag == "v1" ? int(port.number()) : -1;
    if (port.tag == "v2") chip.portAddress = quint32(port.number());

    for (const YamlNode& r : (*variant)["memory_map"].list) {
        if (r.tag != "Nvm" && r.tag != "Ram") continue;
        if (!r["cores"].list.isEmpty() && !containsText(r["cores"], coreName)) continue;
        if (r["is_alias"].boolean(false)) continue;  // the same memory at a second address
        const quint64 start = r["range"]["start"].number();
        const quint64 end = r["range"]["end"].number();
        if (end <= start || end > 0x100000000ull) continue;
        Region region;
        region.start = quint32(start);
        region.size = quint32(std::min<quint64>(end - start, 0xFFFFFFFFull));
        region.nonVolatile = r.tag == "Nvm";
        region.executable = r["access"]["execute"].boolean(true);
        chip.regions.append(region);
    }

    for (const YamlNode& wanted : (*variant)["flash_algorithms"].list) {
        for (const YamlNode& a : root["flash_algorithms"].list) {
            if (a["name"].text != wanted.text) continue;
            if (!a["cores"].list.isEmpty() && !containsText(a["cores"], coreName)) continue;
            try {
                chip.algorithms.append({wanted.text, a["default"].boolean(false), readAlgorithm(a)});
            } catch (const std::runtime_error&) {
                // One the engine cannot use. When it is needed, "no algorithm" is reported.
            }
        }
    }
    return chip;
}

QList<ChipDatabase::Outline> ChipDatabase::outlineOf(const QString& yaml, QString* family) {
    // "- name: X" at the indentation of the variants, the lines "- X" below "package_variants:",
    // and the first "type:" and "ap:" of each variant. Much faster than reading the whole file properly.
    QList<Outline> outlines;
    bool inVariants = false;
    int variantIndent = -1;
    int packageIndent = -1;
    const auto plain = [](QStringView text) { return text.trimmed().toString().remove('\'').remove('"'); };
    for (const QStringView line : QStringView(yaml).split(u'\n')) {
        const QStringView text = line.trimmed();
        if (text.isEmpty() || text.startsWith(u'#')) continue;
        const int indent = int(text.data() - line.data());
        if (!inVariants) {
            inVariants = indent == 0 && text == QLatin1String("variants:");
            if (family && indent == 0 && text.startsWith(QLatin1String("name:"))) *family = plain(text.mid(5));
            continue;
        }
        if (indent == 0 && !text.startsWith(u'-')) break;
        if (packageIndent >= 0) {
            if (indent >= packageIndent && text.startsWith(QLatin1String("- "))) {
                if (!outlines.isEmpty()) outlines.last().partNumbers.append(plain(text.mid(2)));
                continue;
            }
            packageIndent = -1;
        }
        if (text.startsWith(QLatin1String("- name:"))) {
            if (variantIndent < 0) variantIndent = indent;
            if (indent == variantIndent) outlines.append({plain(text.mid(7)), {}, {}, -1, 0});
        } else if (text == QLatin1String("package_variants:")) {
            packageIndent = indent;
        } else if (text.startsWith(QLatin1String("type:")) && !outlines.isEmpty() && outlines.last().core.isEmpty()) {
            outlines.last().core = plain(text.mid(5));
        } else if (text.startsWith(QLatin1String("ap: !v")) && !outlines.isEmpty() && outlines.last().accessPort < 0
                   && outlines.last().portAddress == 0) {
            bool ok = false;
            const uint port = plain(text.mid(8)).toUInt(&ok, 0);
            if (ok && text.at(6) == u'1') outlines.last().accessPort = int(port);
            else if (ok) outlines.last().portAddress = port;
        }
    }
    return outlines;
}

QStringList ChipDatabase::namesIn(const QString& yaml) {
    QStringList names;
    for (const Outline& o : outlineOf(yaml)) names << o.name << o.partNumbers;
    return names;
}

void ChipDatabase::buildIndex() {
    if (!m_files.isEmpty()) return;
    for (const QString& folder : m_folders) {
        const QDir dir(folder);
        for (const QString& fileName : dir.entryList({"*.yaml"}, QDir::Files, QDir::Name)) {
            QFile file(dir.filePath(fileName));
            if (!file.open(QIODevice::ReadOnly)) continue;
            const QString yaml = QString::fromUtf8(file.readAll());
            QString family;
            for (const Outline& o : outlineOf(yaml, &family)) {
                for (const QString& name : QStringList{o.name} + o.partNumbers) {
                    const QString key = name.toLower();
                    if (!m_files.contains(key)) m_files.insert(key, file.fileName());
                }
                if (isCortexM(o.core)) m_chips.append({family, o.name, o.core, o.accessPort, o.portAddress});
            }
        }
    }
}

const QList<ChipDatabase::Entry>& ChipDatabase::chips() {
    buildIndex();
    return m_chips;
}

int ChipDatabase::chipCount() {
    buildIndex();
    return int(m_files.size());
}

std::optional<DatabaseChip> ChipDatabase::find(const QString& name, const QString& descriptionFile, QString* error) {
    QString path = descriptionFile;
    if (path.isEmpty()) {
        buildIndex();
        path = m_files.value(name.trimmed().toLower());
    }
    if (path.isEmpty()) {
        if (error) *error = QString("ColdHex has no data for %1.").arg(name);
        return std::nullopt;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QString("Cannot open %1: %2").arg(path, file.errorString());
        return std::nullopt;
    }
    return DatabaseChip::fromYaml(QString::fromUtf8(file.readAll()), name.trimmed(), error);
}
