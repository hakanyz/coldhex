#include "NativeEngine.h"
#include "ConnectionAdvice.h"
#include "core/HexParser.h"
#include "native/CmsisDapProbe.h"
#include "native/ReadProtection.h"
#include "native/StLinkProbe.h"
#include <QFile>
#include <QFileInfo>
#include <QTimer>
#include <algorithm>
#include <map>

using native::ProbeError;

namespace {

constexpr uint64_t kReadBlock = 16 * 1024;

QString hex(uint32_t value) {
    return QString("0x%1").arg(value, 8, 16, QLatin1Char('0'));
}

QString stepName(native::FlashStep step) {
    switch (step) {
    case native::FlashStep::Erase: return "Erasing";
    case native::FlashStep::Program: return "Programming";
    case native::FlashStep::Verify: return "Verifying";
    }
    return {};
}

// Advice in plain words. The texts are shared with the other engines.
QString adviceFor(const ProbeError& error) {
    switch (error.kind()) {
    case ProbeError::Kind::NoTarget: return ConnectionAdvice::explain("Connecting to the chip was unsuccessful");
    case ProbeError::Kind::Usb: return ConnectionAdvice::explain("access is denied");
    case ProbeError::Kind::Wait:
    case ProbeError::Kind::Fault:
    case ProbeError::Kind::Timeout: return ConnectionAdvice::generic();
    default: return {};
    }
}

bool meansConnectionLost(ProbeError::Kind kind) {
    return kind == ProbeError::Kind::Usb || kind == ProbeError::Kind::NoTarget || kind == ProbeError::Kind::Wait
           || kind == ProbeError::Kind::Timeout;
}

native::ProbeDescription chooseProbe(const QString& selector) {
    for (const native::ProbeDescription& p : native::listAttachedProbes()) {
        if (!NativeEngine::selectorMatches(selector, p.vendorId, p.productId, QString::fromStdString(p.serial))) continue;
        if (!p.path.empty()) return p;
        if (selector.isEmpty()) continue;
        if (p.family == native::ProbeFamily::JLink) {
            throw ProbeError(ProbeError::Kind::Unsupported,
                             "A J-Link needs SEGGER's J-Link software. Install it from segger.com, then start ColdHex again.");
        }
        throw ProbeError(ProbeError::Kind::Unsupported, "The driver of this probe is missing. Help > System Check says what to install.");
    }
    throw ProbeError(ProbeError::Kind::Usb, "The probe is not connected to the computer any more. Check the USB cable.");
}

std::unique_ptr<native::DebugProbe> openProbe(const QString& selector) {
    const native::ProbeDescription description = chooseProbe(selector);
    // The search for new probes may hold the probe for a moment.
    for (int attempt = 0;; ++attempt) {
        try {
            if (description.family == native::ProbeFamily::StLink) {
                return std::make_unique<native::StLinkProbe>(native::openUsbPipe(description));
            }
            return std::make_unique<native::CmsisDapProbe>(native::openUsbPipe(description), description.name);
        } catch (const ProbeError& error) {
            if (error.kind() != ProbeError::Kind::Usb || attempt == 5) throw;
        }
        QThread::msleep(200);
    }
}

}  // namespace

struct NativeEngine::Session {
    NativeEngine& engine;
    const TargetSettings& settings;
    native::DebugProbe& probe;
    native::ArmTarget& target;
    std::optional<DatabaseChip> chip;
    QString chipError;
    int lastPercent = -1;
    std::optional<int> protection;

    native::ConnectReport connect() {
        // Some locked chips do not let the debugger reach the core at all. Say so, instead of
        // reporting a connection that fails for no visible reason.
        const auto method = native::ReadProtection::forChip(settings.chipName.toStdString());
        if (method && method->worksWithoutCore()) {
            probe.attach();
            if (method->level(probe) != 0) {
                throw ProbeError(ProbeError::Kind::Protected, "The chip is locked. Unlock opens it and erases the whole flash.");
            }
        }
        return target.connect(settings.connectUnderReset ? native::ConnectMode::UnderReset : native::ConnectMode::Normal);
    }

    // After Lock and Unlock. The change is made; a chip that does not answer now needs new power.
    void restart() {
        try {
            target.reset();
        } catch (const ProbeError& error) {
            if (error.kind() == ProbeError::Kind::Usb) throw;
        }
    }

    // The protection level, or empty when it cannot be told for this chip.
    std::optional<int> readProtection() {
        const auto method = native::ReadProtection::forChip(settings.chipName.toStdString());
        if (!method) return std::nullopt;
        try {
            return method->level(probe);
        } catch (const ProbeError& error) {
            // Most likely another chip than the selected one, without this register.
            if (meansConnectionLost(error.kind())) throw;
            return std::nullopt;
        }
    }

    // Says clearly why the flash cannot be used, instead of failing somewhere in the middle.
    void refuseWhenProtected() {
        const int level = readProtection().value_or(0);
        if (level == 1) {
            throw ProbeError(ProbeError::Kind::Protected,
                             "The chip is locked (read protection level 1): its flash cannot be read or written. "
                             "Unlock removes the protection and erases the whole flash.");
        }
        if (level == 2) {
            throw ProbeError(ProbeError::Kind::Protected,
                             "The chip is locked for good (read protection level 2). It cannot be read or written any more.");
        }
    }

    const DatabaseChip& chipData() const {
        if (!chip) throw ProbeError(ProbeError::Kind::Unsupported, chipError.toStdString());
        return *chip;
    }

    void progress(const QString& what, uint64_t done, uint64_t total) {
        if (engine.m_cancel) throw ProbeError(ProbeError::Kind::Cancelled, "cancelled");
        // 100 is left for the final result, so the bar is not full while work is still going on.
        const int percent = total == 0 ? 0 : int(std::min<uint64_t>(99, done * 100 / total));
        if (percent == lastPercent) return;
        lastPercent = percent;
        NativeEngine* e = &engine;
        QMetaObject::invokeMethod(e, [e, percent, what]() {
            emit e->progressChanged(percent, QString("%1 %2%").arg(what).arg(percent));
        }, Qt::QueuedConnection);
    }

    native::FlashProgrammer programmerFor(uint32_t address) {
        const DatabaseChip& data = chipData();
        const std::optional<native::FlashAlgorithm> algorithm = data.algorithmFor(address);
        if (!algorithm) {
            throw ProbeError(ProbeError::Kind::Unsupported,
                             QString("%1 has no flash at %2 that ColdHex can write.").arg(data.name, hex(address)).toStdString());
        }
        const std::optional<native::RamArea> ram = data.ramFor(*algorithm);
        if (!ram) throw ProbeError(ProbeError::Kind::Unsupported, "no RAM is known for the flash algorithm");
        return native::FlashProgrammer(target, *algorithm, *ram);
    }

    // Splits a firmware by the flash algorithm it needs: a file may also contain option bytes or
    // similar areas. Calls `action` once for each, with the share of the progress bar it has.
    void forEachFlash(const std::vector<native::FirmwareSegment>& firmware, int steps,
                      const std::function<void(native::FlashProgrammer&, const std::vector<native::FirmwareSegment>&)>& action) {
        std::map<uint32_t, std::vector<native::FirmwareSegment>> groups;
        for (const native::FirmwareSegment& segment : firmware) {
            const std::optional<native::FlashAlgorithm> algorithm = chipData().algorithmFor(segment.address);
            groups[algorithm ? algorithm->flashStart : segment.address].push_back(segment);
        }
        // Everything is prepared before the first change to the chip.
        std::vector<std::pair<native::FlashProgrammer, const std::vector<native::FirmwareSegment>*>> jobs;
        for (const auto& group : groups) jobs.emplace_back(programmerFor(group.second.front().address), &group.second);

        const uint64_t parts = uint64_t(jobs.size()) * uint64_t(steps);
        uint64_t part = 0;
        std::optional<native::FlashStep> current;
        for (auto& [programmer, segments] : jobs) {
            current.reset();
            programmer.setProgress([&](native::FlashStep step, uint64_t done, uint64_t total) {
                if (current && *current != step) ++part;
                current = step;
                const uint64_t thousandths = total == 0 ? 1000 : done * 1000 / total;
                progress(stepName(step), part * 1000 + thousandths, parts * 1000);
                return true;
            });
            action(programmer, *segments);
            ++part;
        }
    }
};

NativeEngine::NativeEngine(const QStringList& chipFolders, QObject* parent)
    : IProgrammerEngine(parent), m_worker(new QObject), m_chips(chipFolders), m_memoryMaps(chipFolders)
{
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.setObjectName("NativeEngine");
    m_thread.start();
}

NativeEngine::~NativeEngine() {
    m_cancel = true;
    m_thread.quit();
    m_thread.wait();
}

bool NativeEngine::isAvailable() {
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    return true;
#else
    return false;
#endif
}

bool NativeEngine::selectorMatches(const QString& selector, uint16_t vendorId, uint16_t productId, const QString& serial) {
    if (selector.isEmpty()) return true;  // any probe will do
    const QStringList parts = selector.split(':');
    bool okVendor = false, okProduct = false;
    // Settings of older versions may have the number of the USB interface behind the product: "0001-0".
    const uint vendor = parts.value(0).toUInt(&okVendor, 16);
    const uint product = parts.value(1).section('-', 0, 0).toUInt(&okProduct, 16);
    if (!okVendor || !okProduct || vendor != vendorId || product != productId) return false;
    const QString wanted = parts.value(2);
    return wanted.isEmpty() || serial.isEmpty() || wanted.compare(serial, Qt::CaseInsensitive) == 0;
}

std::vector<native::FirmwareSegment> NativeEngine::readFirmware(const QString& filePath, uint32_t baseAddress, QString* error) {
    HexParseResult file;
    switch (HexParser::detectFormat(filePath)) {
    case FileFormat::RawBinary: file = HexParser::analyzeBinFile(filePath, baseAddress); break;
    case FileFormat::IntelHex: file = HexParser::analyzeHexFile(filePath); break;
    case FileFormat::Elf: file = HexParser::analyzeElfFile(filePath); break;
    default: file.errorMessage = QString("ColdHex cannot read a .%1 file.").arg(QFileInfo(filePath).suffix()); break;
    }
    std::vector<native::FirmwareSegment> firmware;
    if (file.success) {
        for (const HexSegment& s : file.segments) firmware.push_back({s.address, {s.data.begin(), s.data.end()}});
        if (firmware.empty()) file.errorMessage = "The file is empty: " + filePath;
    }
    if (firmware.empty() && error) *error = file.errorMessage;
    return firmware;
}

void NativeEngine::log(const QString& text, EngineLogLevel level) {
    QMetaObject::invokeMethod(this, [this, text, level]() { emit logMessage(text, level); }, Qt::QueuedConnection);
}

void NativeEngine::configureTarget(const TargetSettings& settings) {
    const bool targetChanged = settings.chipName != m_target.chipName || settings.probeId != m_target.probeId
                               || settings.chipDescriptionPath != m_target.chipDescriptionPath
                               || settings.connectUnderReset != m_target.connectUnderReset;
    m_target = settings;
    if (targetChanged && m_connected && !m_busy) {
        m_connected = false;
        emit disconnected();
    }
}

// Runs in the worker thread.
NativeEngine::Outcome NativeEngine::run(const TargetSettings& settings, const Work& work) {
    Outcome outcome;
    try {
        QString chipError;
        std::optional<DatabaseChip> chip = m_chips.find(settings.chipName, settings.chipDescriptionPath, &chipError);
        if (chip && !canServe(chip->name, chip->core, chip->accessPort, chip->portAddress)) {
            throw ProbeError(ProbeError::Kind::Unsupported, "ColdHex cannot connect to this chip: it needs JTAG or special steps that are not supported.");
        }
        native::ChipAccess access;
        if (chip) access = native::ChipAccess::forChip(chip->name.toStdString(), chip->core.toStdString(), uint8_t(std::max(0, chip->accessPort)),
                                                             chip->portAddress);
        const std::unique_ptr<native::DebugProbe> probe = openProbe(settings.probeId);
        probe->setSpeed(settings.speedKhz);
        native::ArmTarget target(*probe, access);
        Session session{*this, settings, *probe, target, std::move(chip), chipError, -1, std::nullopt};
        work(session);
        target.disconnect();
        outcome.protection = session.protection;
        outcome.ok = true;
    } catch (const ProbeError& error) {
        outcome.error = QString::fromUtf8(error.what());
        outcome.connectionLost = meansConnectionLost(error.kind());
        outcome.locked = error.kind() == ProbeError::Kind::Protected;
        outcome.advice = adviceFor(error);
    } catch (const std::exception& error) {
        outcome.error = QString::fromUtf8(error.what());
    }
    return outcome;
}

void NativeEngine::start(const QString& action, bool connecting, Work work) {
    m_busy = true;
    m_cancel = false;
    emit operationStarted(action);
    emit logMessage(action, EngineLogLevel::Debug);
    QMetaObject::invokeMethod(m_worker, [this, settings = m_target, action, connecting, work = std::move(work)]() {
        const Outcome outcome = run(settings, work);
        QMetaObject::invokeMethod(this, [=]() { finish(action, connecting, outcome); }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void NativeEngine::finish(const QString& action, bool connecting, const Outcome& outcome) {
    m_busy = false;
    if (!outcome.ok && m_cancel) {
        emit logMessage("Operation cancelled by user.", EngineLogLevel::Warning);
        emit operationFinished(false, "Operation cancelled.");
        return;
    }
    if (!outcome.ok) {
        emit logMessage(outcome.error, EngineLogLevel::Error);
        if (!outcome.advice.isEmpty()) emit logMessage(outcome.advice, EngineLogLevel::Warning);
    }
    if (connecting) {
        m_connected = outcome.ok;
        emit connected(outcome.ok, outcome.ok ? m_target.chipName : outcome.advice);
    } else if (outcome.connectionLost && m_connected) {
        m_connected = false;
        emit disconnected();
    }
    const QString message = outcome.ok ? QString("%1 completed successfully.").arg(action) : QString("%1 failed.").arg(action);
    emit progressChanged(outcome.ok ? 100 : 0, message);
    emit logMessage(message, outcome.ok ? EngineLogLevel::Success : EngineLogLevel::Error);
    if (outcome.locked) emit refusedAsLocked();
    emit operationFinished(outcome.ok, message);
    // Last, because the window may ask the user something now.
    if (connecting && outcome.ok && outcome.protection) emit protectionDetected(*outcome.protection);
}

void NativeEngine::refuse(const QString& reason) {
    emit logMessage(reason, EngineLogLevel::Error);
    QTimer::singleShot(0, this, [this, reason]() { emit operationFinished(false, reason); });
}

bool NativeEngine::connectTarget(const QString& chipName, uint32_t speedKhz, const QString& probeId) {
    if (m_busy) return false;
    TargetSettings settings = m_target;
    settings.chipName = chipName;
    settings.speedKhz = speedKhz;
    settings.probeId = probeId;
    configureTarget(settings);

    start(QString("Connecting to target: %1 (%2 kHz)").arg(chipName).arg(speedKhz), true, [](Session& s) {
        s.engine.log(QString("ColdHex engine: %1, firmware %2").arg(QString::fromStdString(s.probe.name()),
                                                                    QString::fromStdString(s.probe.firmware())), EngineLogLevel::Info);
        const native::ConnectReport report = s.connect();
        s.engine.log(QString("%1, debug port %2").arg(QString::fromStdString(report.core), hex(report.debugPortId)), EngineLogLevel::Info);
        if (s.settings.connectUnderReset && !report.resetPinWorks && s.target.access().resetPin == native::ChipAccess::ResetPin::Hold) {
            s.engine.log("Pulling the reset pin had no effect (is NRST connected?). The chip was restarted through the "
                         "debug port instead.", EngineLogLevel::Warning);
        }
        s.protection = s.readProtection();
        if (!s.chip) s.engine.log(s.chipError + " Its flash cannot be erased or written.", EngineLogLevel::Warning);
    });
    return true;
}

void NativeEngine::disconnectTarget() {
    if (m_busy) cancelCurrentOperation();
    m_connected = false;
    emit disconnected();
    emit logMessage("Target disconnected.", EngineLogLevel::Info);
}

void NativeEngine::checkTargetConnection() {
    if (!m_connected || m_busy || m_checking) return;
    m_checking = true;
    QMetaObject::invokeMethod(m_worker, [this, settings = m_target]() {
        const Outcome outcome = run(settings, [](Session& s) { s.target.connect(native::ConnectMode::Normal); });
        QMetaObject::invokeMethod(this, [this, outcome]() {
            m_checking = false;
            // Another program may be using the probe: that says nothing about the target.
            if (outcome.ok || !outcome.connectionLost || !m_connected || m_busy) return;
            m_connected = false;
            emit logMessage("The target no longer answers. The connection is closed.", EngineLogLevel::Warning);
            emit disconnected();
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

bool NativeEngine::canServe(const QString& chipName, const QString& core, int accessPort, quint32 portAddress) {
    if (accessPort < 0 && portAddress == 0) return false;  // the data does not say where the core is
    if (core != "armv6m" && core != "armv7m" && core != "armv7em" && core != "armv8m") return false;
    // These need steps of their own to connect or to restart, such as switching on clocks, waking a
    // mailbox or working around a boot program, or can only be reached with JTAG (CC13, CC26).
    static const char* const special[] = {
        "STM32N6", "GD32H7", "N32H7", "XMC1", "PIC32CM", "OL23", "S32K3", "MKL82",
        "CC13", "CC23", "CC26", "CC27", "MAX32690", "BS21", "ASR6601"};
    return std::none_of(std::begin(special), std::end(special),
                        [&](const char* prefix) { return chipName.startsWith(QLatin1String(prefix), Qt::CaseInsensitive); });
}

bool NativeEngine::probeStillListed(const QString& connectedSelector, const QStringList& listedSelectors) {
    if (connectedSelector.isEmpty()) return !listedSelectors.isEmpty();
    return listedSelectors.contains(connectedSelector);
}

ChipMemoryMap NativeEngine::queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) {
    ChipMemoryMap map;
    const std::optional<DatabaseChip> chip = m_memoryMaps.find(chipName, chipDescriptionPath);
    if (!chip) return map;
    for (const DatabaseChip::Region& r : chip->joinedRegions()) map.regions.append({r.start, r.size, r.nonVolatile});
    return map;
}

QString NativeEngine::coreName(const QString& chipName, const QString& chipDescriptionPath) {
    if (chipName.startsWith("Cortex-M", Qt::CaseInsensitive)) return chipName;
    const std::optional<DatabaseChip> chip = m_memoryMaps.find(chipName, chipDescriptionPath);
    const QString core = chip ? chip->core : QString();
    if (core == "armv6m") return "Cortex-M0";
    if (core == "armv7m") return "Cortex-M3";
    if (core == "armv8m") return "Cortex-M33";
    return "Cortex-M4";
}

void NativeEngine::requestChipList() {
    QMetaObject::invokeMethod(m_worker, [this]() {
        QList<ChipEntry> chips;
        for (const ChipDatabase::Entry& e : m_chips.chips()) {
            if (!canServe(e.name, e.core, e.accessPort, e.portAddress)) continue;
            // The chips of resources/chips are added by ChipSelector together with the user's files.
            chips.append({e.family, e.name, QString()});
        }
        // For a chip that is missing: everything but the flash works with these.
        if (!chips.isEmpty()) {
            for (const char* core : {"Cortex-M0", "Cortex-M0+", "Cortex-M3", "Cortex-M4", "Cortex-M7", "Cortex-M23", "Cortex-M33"}) {
                chips.append({"Generic", core, QString()});
            }
        }
        QMetaObject::invokeMethod(this, [this, chips]() {
            emit chipListReady(!chips.isEmpty(), chips, chips.isEmpty() ? "The chip data of ColdHex is missing." : QString());
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

QList<ProbeInfo> NativeEngine::probesForList(const std::vector<native::ProbeDescription>& attached) {
    QList<ProbeInfo> list;
    for (const native::ProbeDescription& p : attached) {
        if (p.path.empty() && p.family != native::ProbeFamily::JLink) continue;
        ProbeInfo info;
        info.vendorId = QString("%1").arg(p.vendorId, 4, 16, QLatin1Char('0')).toUpper();
        info.productId = QString("%1").arg(p.productId, 4, 16, QLatin1Char('0')).toUpper();
        // Without a ':' in it: the selector is split there.
        const QString serial = QString::fromStdString(p.serial);
        if (!serial.contains(':')) info.serialNumber = serial;
        info.displayName = QString::fromStdString(p.name);
        if (p.family == native::ProbeFamily::StLink) {
            const bool v2 = p.productId == 0x3748;
            const bool v3 = p.productId == 0x374D || p.productId == 0x374E || p.productId == 0x374F
                            || p.productId == 0x3753 || p.productId == 0x3754 || p.productId == 0x3755 || p.productId == 0x3757;
            info.displayName = v2 ? "STLink V2" : v3 ? "STLink V3" : "STLink V2-1";
        }
        info.identifier = info.displayName;
        list.append(info);
    }
    return list;
}

void NativeEngine::requestProbeList() {
    if (m_listing) return;
    m_listing = true;
    QMetaObject::invokeMethod(m_worker, [this]() {
        const QList<ProbeInfo> probes = probesForList(native::listAttachedProbes());
        QMetaObject::invokeMethod(this, [this, probes]() {
            m_listing = false;
            emit probeListReady(true, probes, QString());
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void NativeEngine::describeProbe(const QString& selector) {
    QMetaObject::invokeMethod(m_worker, [this, selector]() {
        ProbeDetails details;
        QString problem;
        try {
            const std::unique_ptr<native::DebugProbe> probe = openProbe(selector);
            details.name = QString::fromStdString(probe->name());
            details.firmware = QString::fromStdString(probe->firmware());
            details.voltage = probe->targetVoltage().value_or(-1);
        } catch (const std::exception& error) {
            problem = QString::fromUtf8(error.what());
        }
        QMetaObject::invokeMethod(this, [this, selector, details, problem]() {
            emit probeDescribed(selector, details, problem.isEmpty(), problem);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void NativeEngine::waitUntilProbeIsFree() {
    QMetaObject::invokeMethod(m_worker, []() {}, Qt::BlockingQueuedConnection);
}

void NativeEngine::eraseTarget(bool) {
    if (m_busy) return;
    start("Erasing target chip (Chip Erase)...", false, [](Session& s) {
        const DatabaseChip::Region* flash = s.chipData().mainFlash();
        if (!flash) throw ProbeError(ProbeError::Kind::Unsupported, "the flash of this chip is not known");
        native::FlashProgrammer programmer = s.programmerFor(flash->start);
        programmer.setProgress([&s](native::FlashStep step, uint64_t done, uint64_t total) {
            s.progress(stepName(step), done, total);
            return true;
        });
        s.connect();
        s.refuseWhenProtected();
        programmer.eraseAll();
        s.target.resetAndHalt();
    });
}

void NativeEngine::programFile(const QString& filePath, uint32_t baseAddress, bool verify) {
    if (m_busy) return;
    QString error;
    const std::vector<native::FirmwareSegment> firmware = readFirmware(filePath, baseAddress, &error);
    if (firmware.empty()) return refuse(error);

    start(QString("Flashing: %1").arg(QFileInfo(filePath).fileName()), false, [firmware, verify](Session& s) {
        bool connected = false;
        s.forEachFlash(firmware, verify ? 3 : 2, [&](native::FlashProgrammer& programmer, const std::vector<native::FirmwareSegment>& part) {
            if (!connected) {
                s.connect();
                s.refuseWhenProtected();
            }
            connected = true;
            programmer.program(part);
            if (verify) programmer.verify(part);
        });
        // The chip waits at the start of the new program; "Reset after flash" lets it run.
        s.target.resetAndHalt();
        s.target.leaveHalted();
    });
}

void NativeEngine::verifyFile(const QString& filePath, uint32_t baseAddress) {
    if (m_busy) return;
    QString error;
    const std::vector<native::FirmwareSegment> firmware = readFirmware(filePath, baseAddress, &error);
    if (firmware.empty()) return refuse(error);

    start(QString("Verifying: %1").arg(QFileInfo(filePath).fileName()), false, [firmware](Session& s) {
        s.connect();
        s.refuseWhenProtected();
        s.forEachFlash(firmware, 1, [](native::FlashProgrammer& programmer, const std::vector<native::FirmwareSegment>& part) {
            programmer.verify(part);
        });
    });
}

void NativeEngine::readMemory(uint64_t address, uint64_t byteCount, const QString& outputFile) {
    if (m_busy || byteCount == 0) return;
    if (address + byteCount > 0x100000000ull) return refuse("The range is outside the memory of the chip.");

    start(QString("Reading %1 bytes from %2").arg(byteCount).arg(hex(uint32_t(address))), false,
          [address, byteCount, outputFile](Session& s) {
        QFile file(outputFile);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            throw std::runtime_error(QString("Cannot write %1: %2").arg(outputFile, file.errorString()).toStdString());
        }
        s.connect();
        // RAM and registers can be read from a locked chip too.
        const bool isFlash = !s.chip || std::any_of(s.chip->regions.begin(), s.chip->regions.end(), [&](const DatabaseChip::Region& r) {
            return r.nonVolatile && address < r.end() && address + byteCount > r.start;
        });
        if (isFlash) s.refuseWhenProtected();
        for (uint64_t done = 0; done < byteCount;) {
            s.progress("Reading", done, byteCount);
            const uint32_t from = uint32_t(address + done);
            const uint32_t skip = from % 4;  // memory is read in whole words
            const uint64_t part = std::min(kReadBlock - skip, byteCount - done);
            std::vector<uint32_t> words(size_t(skip + part + 3) / 4);
            s.probe.readMemory(from - skip, words.data(), words.size());
            QByteArray bytes;
            bytes.reserve(int(part));
            for (uint64_t i = 0; i < part; ++i) bytes.append(char(words[size_t(skip + i) / 4] >> (8 * ((skip + i) % 4))));
            if (file.write(bytes) != bytes.size()) {
                throw std::runtime_error(QString("Cannot write %1: %2").arg(outputFile, file.errorString()).toStdString());
            }
            done += part;
        }
    });
}

void NativeEngine::resetTarget(bool halt) {
    if (m_busy) return;
    start("Resetting target...", false, [halt](Session& s) {
        s.connect();
        if (halt) {
            s.target.resetAndHalt();
            s.target.leaveHalted();
        } else {
            s.target.reset();
        }
    });
}

void NativeEngine::requestCapabilities(const QString& chipName) {
    const auto method = native::ReadProtection::forChip(chipName.trimmed().toStdString());
    const bool known = method.has_value();
    const bool canLock = known && method->canLock();
    QTimer::singleShot(0, this, [this, chipName, known, canLock]() { emit capabilitiesReady(chipName, canLock, known); });
}

void NativeEngine::unlockTarget() {
    if (m_busy) return;
    const auto method = native::ReadProtection::forChip(m_target.chipName.toStdString());
    if (!method) return refuse(QString("No way to unlock %1 is known yet.").arg(m_target.chipName));
    start("Removing read-out protection (the flash will be erased)...", false, [method](Session& s) {
        if (method->worksWithoutCore()) {
            s.probe.attach();
        } else {
            s.connect();
            s.target.resetAndHalt();  // the program must not get in the way
        }
        if (!method->unlock(s.probe)) {
            s.engine.log("The chip is not read-protected.", EngineLogLevel::Info);
        } else {
            s.engine.log("Unlocked. Disconnect the power of the board for a moment, then connect again.", EngineLogLevel::Info);
        }
        if (!method->worksWithoutCore()) s.restart();
    });
}

void NativeEngine::lockTarget() {
    if (m_busy) return;
    const auto method = native::ReadProtection::forChip(m_target.chipName.toStdString());
    if (!method || !method->canLock()) return refuse(QString("No way to lock %1 is known yet.").arg(m_target.chipName));
    start("Setting read-out protection level 1...", false, [method](Session& s) {
        s.connect();
        s.target.resetAndHalt();
        const bool changed = method->lock(s.probe);
        s.restart();
        // Ask the chip: a board must never pass as locked when it is not.
        s.connect();
        if (!method->isLocked(s.probe)) {
            throw ProbeError(ProbeError::Kind::Flash, "The chip does not report the protection, so it may NOT be locked. "
                                                      "Disconnect its power for a moment and try again.");
        }
        s.engine.log(changed ? "Read protection level 1 is set. Disconnect the power of the board for a moment; the flash "
                               "cannot be read afterwards."
                             : "The chip is already read-protected; nothing was changed.", EngineLogLevel::Info);
    });
}

void NativeEngine::cancelCurrentOperation() {
    if (m_busy) m_cancel = true;
}
