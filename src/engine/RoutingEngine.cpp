#include "RoutingEngine.h"
#include "JLinkCommands.h"
#include <QSet>

RoutingEngine::RoutingEngine(IProgrammerEngine* probeRs, IProgrammerEngine* jlink, QObject* parent, IProgrammerEngine* native)
    : IProgrammerEngine(parent), m_probeRs(probeRs), m_jlink(jlink), m_native(native), m_active(probeRs)
{
    // Pass the signals of all engines on as our own. Only one of them is ever busy.
    for (IProgrammerEngine* engine : {m_probeRs, m_jlink, m_native}) {
        if (!engine) continue;
        connect(engine, &IProgrammerEngine::connected, this, &IProgrammerEngine::connected);
        connect(engine, &IProgrammerEngine::protectionDetected, this, &IProgrammerEngine::protectionDetected);
        connect(engine, &IProgrammerEngine::capabilitiesReady, this, &IProgrammerEngine::capabilitiesReady);
        connect(engine, &IProgrammerEngine::disconnected, this, &IProgrammerEngine::disconnected);
        connect(engine, &IProgrammerEngine::operationStarted, this, &IProgrammerEngine::operationStarted);
        connect(engine, &IProgrammerEngine::progressChanged, this, &IProgrammerEngine::progressChanged);
        connect(engine, &IProgrammerEngine::logMessage, this, &IProgrammerEngine::logMessage);
        connect(engine, &IProgrammerEngine::operationFinished, this, &IProgrammerEngine::operationFinished);
    }
    // An answer that comes after the engine was changed is not wanted any more.
    for (IProgrammerEngine* engine : {m_probeRs, m_native}) {
        if (!engine) continue;
        const auto isWanted = [this, engine]() { return engine == (nativeEnabled() ? m_native : m_probeRs); };
        connect(engine, &IProgrammerEngine::chipListReady, this, [=](bool ok, const QList<ChipEntry>& chips, const QString& error) {
            onChipList(engine, ok, chips, error);
        });
        connect(engine, &IProgrammerEngine::probeListReady, this, [=](bool ok, const QList<ProbeInfo>& probes, const QString& error) {
            if (isWanted()) emit probeListReady(ok, probes, error);
        });
    }
}

void RoutingEngine::select() {
    IProgrammerEngine* wanted = m_probeRs;
    if (JLinkCommands::isJLinkProbe(m_settings.probeId)) {
        if (m_jlink) wanted = m_jlink;
    } else if (nativeEnabled() && m_native->handlesTarget(m_settings)) {
        wanted = m_native;
    }
    if (wanted == m_active) return;

    if (m_active->isConnected() && !m_active->isBusy()) m_active->disconnectTarget();
    m_active = wanted;
}

void RoutingEngine::setNativeEnabled(bool enabled) {
    if (enabled == m_nativeEnabled || isBusy()) return;
    m_nativeEnabled = enabled;
    select();
    m_active->configureTarget(m_settings);
}

bool RoutingEngine::usesNative() const { return m_native && m_active == m_native; }

void RoutingEngine::configureTarget(const TargetSettings& settings) {
    m_settings = settings;
    select();
    m_active->configureTarget(settings);
}

ChipMemoryMap RoutingEngine::queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) {
    if (m_native) {
        const ChipMemoryMap map = m_native->queryMemoryMap(chipName, chipDescriptionPath);
        if (map.isValid()) return map;
    }
    return m_probeRs->queryMemoryMap(chipName, chipDescriptionPath);
}

bool RoutingEngine::connectTarget(const QString& chipName, uint32_t speedKhz, const QString& probeId) {
    m_settings.chipName = chipName;
    m_settings.speedKhz = speedKhz;
    m_settings.probeId = probeId;
    const IProgrammerEngine* before = m_active;
    select();
    if (m_active != before) m_active->configureTarget(m_settings);  // it has not seen the other settings
    return m_active->connectTarget(chipName, speedKhz, probeId);
}

void RoutingEngine::disconnectTarget() { m_active->disconnectTarget(); }
bool RoutingEngine::isConnected() const { return m_active->isConnected(); }
bool RoutingEngine::isBusy() const {
    return m_active->isBusy() || (usesNative() && m_probeRs->isBusy());  // Lock or Unlock
}
void RoutingEngine::checkTargetConnection() { m_active->checkTargetConnection(); }

void RoutingEngine::eraseTarget(bool fullErase) { m_active->eraseTarget(fullErase); }

IProgrammerEngine* RoutingEngine::protectionEngine() {
    if (!usesNative() || m_native->handlesProtectionOf(m_settings.chipName)) return m_active;
    m_native->waitUntilProbeIsFree();
    m_probeRs->configureTarget(m_settings);
    return m_probeRs;
}

void RoutingEngine::unlockTarget() { protectionEngine()->unlockTarget(); }
void RoutingEngine::lockTarget() { protectionEngine()->lockTarget(); }

void RoutingEngine::requestCapabilities(const QString& chipName) {
    TargetSettings target = m_settings;
    target.chipName = chipName;
    const bool native = nativeEnabled() && m_native->handlesProtectionOf(chipName) && m_native->handlesTarget(target);
    (native ? m_native : m_probeRs)->requestCapabilities(chipName);
}

void RoutingEngine::programFile(const QString& filePath, uint32_t baseAddress, bool verify) {
    m_active->programFile(filePath, baseAddress, verify);
}

void RoutingEngine::verifyFile(const QString& filePath, uint32_t baseAddress) {
    m_active->verifyFile(filePath, baseAddress);
}

void RoutingEngine::readMemory(uint64_t address, uint64_t byteCount, const QString& outputFile) {
    m_active->readMemory(address, byteCount, outputFile);
}

void RoutingEngine::resetTarget(bool halt) { m_active->resetTarget(halt); }
void RoutingEngine::cancelCurrentOperation() {
    m_active->cancelCurrentOperation();
    if (usesNative() && m_probeRs->isBusy()) m_probeRs->cancelCurrentOperation();
}

void RoutingEngine::requestChipList() {
    m_nativeChips.clear();
    m_probeRsChips.clear();
    m_chipListError.clear();
    m_listsToCome = nativeEnabled() ? 2 : 1;
    if (nativeEnabled()) m_native->requestChipList();
    m_probeRs->requestChipList();
}

void RoutingEngine::onChipList(IProgrammerEngine* engine, bool ok, const QList<ChipEntry>& chips, const QString& error) {
    if (m_listsToCome == 0 || (engine == m_native && !nativeEnabled())) return;  // too late
    (engine == m_native ? m_nativeChips : m_probeRsChips) = chips;
    if (!ok && m_chipListError.isEmpty()) m_chipListError = error;
    if (--m_listsToCome > 0) return;

    QList<ChipEntry> all = m_nativeChips;
    QSet<QString> known;
    for (const ChipEntry& chip : m_nativeChips) known.insert(chip.name.toLower());
    for (const ChipEntry& chip : m_probeRsChips) {
        if (!known.contains(chip.name.toLower())) all.append(chip);
    }
    // One of the two is enough.
    emit chipListReady(!all.isEmpty(), all, all.isEmpty() ? m_chipListError : QString());
}

void RoutingEngine::requestProbeList() { (nativeEnabled() ? m_native : m_probeRs)->requestProbeList(); }
