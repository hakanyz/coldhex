#pragma once

#include "IProgrammerEngine.h"

// The engine the window talks to. It owns no hardware code itself: it passes every call on to
// the probe-rs engine, or to the J-Link engine when the selected probe is a J-Link and SEGGER's
// J-Link software is installed (the J-Link engine is then null otherwise). The signals of both
// engines are passed on, so the rest of the program sees one engine.
//
// When setNativeEnabled(true) was called, ColdHex's own engine takes the place of probe-rs for all
// probes but J-Links. Chips it cannot connect to, JTAG, and Lock and Unlock for the chips it has no
// recipe for still go to probe-rs, without the user having to care.
//
// The probe list comes from ColdHex's own engine when it is switched on, otherwise from probe-rs.
// The chip list then holds what either of the two can work with. Memory maps always come from ColdHex's own data; probe-rs is only asked for chips
// that are missing there.
class RoutingEngine : public IProgrammerEngine {
    Q_OBJECT

public:
    // No engine is owned; `jlink` and `native` may be null.
    RoutingEngine(IProgrammerEngine* probeRs, IProgrammerEngine* jlink, QObject* parent = nullptr,
                  IProgrammerEngine* native = nullptr);

    // Works on systems NativeEngine::isAvailable() names. Not while an operation runs. Closes a connection when the engine changes.
    void setNativeEnabled(bool enabled);
    bool nativeEnabled() const { return m_native && m_nativeEnabled; }
    bool usesNative() const;  // for the selected probe

    void configureTarget(const TargetSettings& settings) override;
    ChipMemoryMap queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) override;
    bool connectTarget(const QString& chipName, uint32_t speedKhz, const QString& probeId = QString()) override;
    void disconnectTarget() override;
    bool isConnected() const override;
    bool isBusy() const override;
    void checkTargetConnection() override;

    void eraseTarget(bool fullErase = true) override;
    void unlockTarget() override;
    void lockTarget() override;
    void requestCapabilities(const QString& chipName) override;
    void programFile(const QString& filePath, uint32_t baseAddress, bool verify = true) override;
    void verifyFile(const QString& filePath, uint32_t baseAddress) override;
    void readMemory(uint64_t address, uint64_t byteCount, const QString& outputFile) override;
    void resetTarget(bool halt = false) override;
    void cancelCurrentOperation() override;

    void requestChipList() override;
    void requestProbeList() override;

    // True when calls go to the J-Link engine at the moment.
    bool usesJLink() const { return m_active == m_jlink && m_jlink != nullptr; }

private:
    // Picks the engine for the present settings. A running connection is closed first when the
    // engine changes, since the old engine cannot serve the new target.
    void select();
    void onChipList(IProgrammerEngine* engine, bool ok, const QList<ChipEntry>& chips, const QString& error);
    // The engine for Lock and Unlock, ready to use.
    IProgrammerEngine* protectionEngine();

    IProgrammerEngine* m_probeRs;
    IProgrammerEngine* m_jlink;
    IProgrammerEngine* m_native;
    bool m_nativeEnabled = false;
    IProgrammerEngine* m_active;
    TargetSettings m_settings;  // the last ones

    // Chip lists that are still to come, and what came so far.
    int m_listsToCome = 0;
    QList<ChipEntry> m_nativeChips;
    QList<ChipEntry> m_probeRsChips;
    QString m_chipListError;
};
