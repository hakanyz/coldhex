#pragma once

#include "IProgrammerEngine.h"
#include "JLinkLogProgress.h"
#include <QProcess>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <functional>

class JLinkProbe;
class QTimer;

// Drives SEGGER's J-Link Commander (see JLinkCommands.h). Every command is one run of the
// Commander with a small script. This engine exists so that a J-Link can keep SEGGER's USB
// driver, which Keil needs too.
// The chip data (memory map) and the probe and chip lists come from ColdHex's own engine.
class JLinkEngine : public IProgrammerEngine {
    Q_OBJECT

public:
    JLinkEngine(const QString& commanderPath, IProgrammerEngine* chipData, QObject* parent = nullptr);
    ~JLinkEngine() override;

    void configureTarget(const TargetSettings& settings) override;
    ChipMemoryMap queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) override;
    bool connectTarget(const QString& chipName, uint32_t speedKhz, const QString& probeId = QString()) override;
    void disconnectTarget() override;
    bool isConnected() const override { return m_connected; }
    bool isBusy() const override { return m_state != State::Idle; }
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

    QString commanderPath() const { return m_commander; }
    // Where memory maps come from from now on.
    void setChipData(IProgrammerEngine* chipData) { m_chipData = chipData; }

    // The chip and probe lists come from ColdHex's own engine.
    void requestChipList() override {}
    void requestProbeList() override {}

private slots:
    void onFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onErrorOccurred(QProcess::ProcessError error);
    void onProgressTick();
    void onPingFinished(int exitCode, QProcess::ExitStatus exitStatus);

private:
    enum class State { Idle, Connecting, Checking, Erasing, Programming, Verifying, Reading, Resetting, Protecting };

    // Writes the script, starts the Commander and reports the start.
    bool run(const QString& script, State state, const QString& action);
    // Runs ColdHex's own code with the J-Link as its probe, in a thread of its own. `done` is called
    // in this thread afterwards; `error` is empty after a success.
    void runJob(State state, const QString& action, const std::function<void(JLinkProbe&)>& work,
                const std::function<void(const QString& error)>& done);
    // Calls `next` when the wires are good and the chip is not locked; otherwise says why not.
    void whenOpen(const QString& action, const std::function<void()>& next);
    void changeProtection(bool lock);
    // False, after telling the user, when the chip was found locked.
    bool mayRead(const QString& action);
    void conclude(State done, bool ok, const QString& error, const QString& advice);
    void stopPing();
    bool joinReadParts(QString* error);
    void clearReadJob();
    void startReadingParts(uint64_t address, uint64_t byteCount, State state, const QString& action);
    bool compareVerifyParts(QString* error);
    void followLog();

    QString m_commander;
    IProgrammerEngine* m_chipData;
    QProcess* m_process;
    QProcess* m_pingProcess;
    QTimer* m_progressTimer;
    QTemporaryDir m_scratch;  // scripts and the pieces of a read

    TargetSettings m_target;
    State m_state = State::Idle;
    bool m_connected = false;
    int m_level = -1;  // read-out protection of the connected chip, -1 = not known
    QString m_core = "Cortex-M4";
    QThread* m_job = nullptr;
    bool m_cancelRequested = false;
    bool m_pingIgnoreResult = false;
    uint64_t m_ramAddress = 0x20000000;
    QString m_action;

    // The running read: the pieces the Commander writes and where they are joined.
    QString m_readOutput;
    QStringList m_readParts;
    QList<qint64> m_readPartSizes;
    uint64_t m_readBase = 0;  // address of the first part
    int m_readRetries = 0;    // how often the unfinished parts were tried again

    // The running verify: what the chip has to contain, compared after the pieces are read.
    QByteArray m_verifyImage;
    uint64_t m_verifyBase = 0;

    // The running erase or program: the log file the Commander writes while it works.
    JLinkLogProgress m_logProgress;
    QString m_logFile;
    qint64 m_logPos = 0;
    QByteArray m_logPending;
};
