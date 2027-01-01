#pragma once

#include "IProgrammerEngine.h"
#include "ProbeInspector.h"
#include "core/ChipDatabase.h"
#include "native/DebugProbe.h"
#include "native/FlashProgrammer.h"
#include "native/UsbPipe.h"
#include <QThread>
#include <atomic>
#include <functional>
#include <memory>

// ColdHex's own engine: talks to ST-Link and CMSIS-DAP probes directly, without another program.
//
// Every operation opens the probe, does its work and lets go of the probe again, so that Keil or
// ST-LINK Utility can use it in between. The work runs in a thread of its own.
//
// Not here yet: JTAG, any system but Windows and Linux, and Unlock for chips that need
// a mass erase through the debug port (nRF, SAM, EFM32); RoutingEngine sends that to probe-rs.
class NativeEngine : public IProgrammerEngine {
    Q_OBJECT

public:
    // `chipFolders` hold the chip descriptions (YAML files).
    explicit NativeEngine(const QStringList& chipFolders, QObject* parent = nullptr);
    ~NativeEngine() override;

    // Whether it can talk to probes on this system. The chip data works everywhere.
    static bool isAvailable();

    void configureTarget(const TargetSettings& settings) override;
    ChipMemoryMap queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) override;
    bool connectTarget(const QString& chipName, uint32_t speedKhz, const QString& probeId = QString()) override;
    void disconnectTarget() override;
    bool isConnected() const override { return m_connected; }
    bool isBusy() const override { return m_busy; }
    void checkTargetConnection() override;

    void eraseTarget(bool fullErase = true) override;
    void unlockTarget() override;
    void lockTarget() override;
    void requestCapabilities(const QString& chipName) override;
    bool handlesProtectionOf(const QString& chipName) const override;
    bool handlesTarget(const TargetSettings& settings) override;
    // Whether the engine can connect to such a chip: one with the usual debug port that needs no
    // steps of its own for it.
    static bool canServe(const QString& chipName, const QString& core, int accessPort, quint32 portAddress);
    void programFile(const QString& filePath, uint32_t baseAddress, bool verify = true) override;
    void verifyFile(const QString& filePath, uint32_t baseAddress) override;
    void readMemory(uint64_t address, uint64_t byteCount, const QString& outputFile) override;
    void resetTarget(bool halt = false) override;
    void cancelCurrentOperation() override;

    void requestChipList() override;
    void requestProbeList() override;

    // Asks a probe who it is and which voltage it sees; the answer is probeDescribed(). Not for J-Links.
    void describeProbe(const QString& selector);

    // The attached probes for the list in the window. A probe without a usable driver is left out.
    static QList<ProbeInfo> probesForList(const std::vector<native::ProbeDescription>& attached);

    void waitUntilProbeIsFree() override;

    // True when the selector ("0483:374B" or "0483:374B:SERIAL") means this probe.
    static bool selectorMatches(const QString& selector, uint16_t vendorId, uint16_t productId, const QString& serial);
    // The firmware in a file, without gaps. Empty with `error` set when it cannot be read.
    static std::vector<native::FirmwareSegment> readFirmware(const QString& filePath, uint32_t baseAddress, QString* error);

signals:
    void probeDescribed(const QString& selector, const ProbeDetails& details, bool ok, const QString& error);

private:
    struct Outcome {
        bool ok = false;
        bool connectionLost = false;
        QString error;
        QString advice;
        std::optional<int> protection;  // the level found while connecting
    };
    // What a job works with while the probe is open. Lives in the worker thread.
    struct Session;
    using Work = std::function<void(Session&)>;

    void start(const QString& action, bool connecting, Work work);
    void finish(const QString& action, bool connecting, const Outcome& outcome);
    Outcome run(const TargetSettings& settings, const Work& work);
    void refuse(const QString& reason);
    void log(const QString& text, EngineLogLevel level);  // from any thread

    QThread m_thread;
    QObject* m_worker;  // lives in m_thread; jobs are posted to it
    ChipDatabase m_chips;  // used by the worker thread only
    ChipDatabase m_memoryMaps;  // the same data for the caller's thread: queryMemoryMap(), handlesTarget()
    QString m_askedChip;        // the last question to handlesTarget() about a chip, and the answer
    bool m_servesAskedChip = false;
    std::atomic<bool> m_cancel{false};

    TargetSettings m_target;
    bool m_connected = false;
    bool m_busy = false;
    bool m_checking = false;
    bool m_listing = false;
};
