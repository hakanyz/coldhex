#include "RoutingEngine.h"
#include "JLinkCommands.h"

RoutingEngine::RoutingEngine(IProgrammerEngine* own, IProgrammerEngine* jlink, QObject* parent)
    : IProgrammerEngine(parent), m_own(own), m_jlink(jlink), m_active(own)
{
    // Pass the signals of both engines on as our own. Only one of them is ever busy.
    for (IProgrammerEngine* engine : {m_own, m_jlink}) {
        if (!engine) continue;
        connect(engine, &IProgrammerEngine::connected, this, &IProgrammerEngine::connected);
        connect(engine, &IProgrammerEngine::protectionDetected, this, &IProgrammerEngine::protectionDetected);
        connect(engine, &IProgrammerEngine::refusedAsLocked, this, &IProgrammerEngine::refusedAsLocked);
        connect(engine, &IProgrammerEngine::capabilitiesReady, this, &IProgrammerEngine::capabilitiesReady);
        connect(engine, &IProgrammerEngine::disconnected, this, &IProgrammerEngine::disconnected);
        connect(engine, &IProgrammerEngine::operationStarted, this, &IProgrammerEngine::operationStarted);
        connect(engine, &IProgrammerEngine::progressChanged, this, &IProgrammerEngine::progressChanged);
        connect(engine, &IProgrammerEngine::logMessage, this, &IProgrammerEngine::logMessage);
        connect(engine, &IProgrammerEngine::operationFinished, this, &IProgrammerEngine::operationFinished);
    }
    connect(m_own, &IProgrammerEngine::chipListReady, this, &IProgrammerEngine::chipListReady);
    connect(m_own, &IProgrammerEngine::probeListReady, this, &IProgrammerEngine::probeListReady);
}

void RoutingEngine::select() {
    IProgrammerEngine* wanted = m_jlink && JLinkCommands::isJLinkProbe(m_settings.probeId) ? m_jlink : m_own;
    if (wanted == m_active) return;

    if (m_active->isConnected() && !m_active->isBusy()) m_active->disconnectTarget();
    m_active = wanted;
}

void RoutingEngine::configureTarget(const TargetSettings& settings) {
    m_settings = settings;
    select();
    m_active->configureTarget(settings);
}

ChipMemoryMap RoutingEngine::queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) {
    return m_own->queryMemoryMap(chipName, chipDescriptionPath);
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
bool RoutingEngine::isBusy() const { return m_active->isBusy(); }
void RoutingEngine::checkTargetConnection() { m_active->checkTargetConnection(); }
void RoutingEngine::waitUntilProbeIsFree() { m_active->waitUntilProbeIsFree(); }

void RoutingEngine::eraseTarget(bool fullErase) { m_active->eraseTarget(fullErase); }
void RoutingEngine::unlockTarget() { m_active->unlockTarget(); }
void RoutingEngine::lockTarget() { m_active->lockTarget(); }
void RoutingEngine::requestCapabilities(const QString& chipName) { m_own->requestCapabilities(chipName); }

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
void RoutingEngine::cancelCurrentOperation() { m_active->cancelCurrentOperation(); }

void RoutingEngine::requestChipList() { m_own->requestChipList(); }
void RoutingEngine::requestProbeList() { m_own->requestProbeList(); }
