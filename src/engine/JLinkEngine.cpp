#include "JLinkEngine.h"
#include "JLinkCommands.h"
#include "JLinkProbe.h"
#include "core/HexParser.h"
#include "native/ReadProtection.h"
#include <algorithm>
#include <memory>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimer>

namespace {

// A read is done in pieces of this size, one Commander command each; a finished piece is a
// file on disk, which is the only live progress the Commander gives.
constexpr uint64_t kReadChunk = 64 * 1024;
// How often the parts a failed read did not finish are read again.
constexpr int kReadRetries = 2;

const char* const kLocked = "The chip is locked (read protection level 1): its flash cannot be read or written. "
                            "Unlock removes the protection and erases the whole flash.";

// Throws when the J-Link does not read the same twice from the debug logic, whose content is known.
// A bad wire gives shifted data without any error, and SEGGER's software may then take an open chip
// for a locked one and erase it.
void checkWires(JLinkProbe& probe) {
    uint32_t first[8] = {}, second[8] = {};
    probe.readMemory(0xE00FF000, first, 8);
    probe.readMemory(0xE00FF000, second, 8);
    const uint32_t cpuId = probe.readWord(0xE000ED00);
    if (!std::equal(std::begin(first), std::end(first), second) || (cpuId >> 24) != 0x41) {
        throw native::ProbeError(native::ProbeError::Kind::Protocol,
                                 "the J-Link reads wrong data from the chip. Check the cables, above all GND, or lower the speed");
    }
}

// Lines of the Commander output worth showing in the console after a successful run.
bool isInteresting(const QString& line) {
    static const QRegularExpression keys(
        R"(^(Found |VTref|Firmware:|Hardware version|Erasing|Erase|Programming|Verifying|Comparing|Downloading|Script processing))");
    return keys.match(line).hasMatch();
}

}  // namespace

JLinkEngine::JLinkEngine(const QString& commanderPath, IProgrammerEngine* chipData, QObject* parent)
    : IProgrammerEngine(parent),
      m_commander(commanderPath),
      m_chipData(chipData),
      m_process(new QProcess(this)),
      m_pingProcess(new QProcess(this)),
      m_progressTimer(new QTimer(this))
{
    m_process->setProcessChannelMode(QProcess::MergedChannels);  // the Commander writes to both
    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &JLinkEngine::onFinished);
    connect(m_process, &QProcess::errorOccurred, this, &JLinkEngine::onErrorOccurred);

    m_pingProcess->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_pingProcess, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &JLinkEngine::onPingFinished);

    m_progressTimer->setInterval(200);
    connect(m_progressTimer, &QTimer::timeout, this, &JLinkEngine::onProgressTick);
}

JLinkEngine::~JLinkEngine() {
    stopPing();
    if (m_job) m_job->wait();
    if (m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

void JLinkEngine::configureTarget(const TargetSettings& settings) {
    const bool targetChanged = settings.chipName != m_target.chipName
                               || settings.probeId != m_target.probeId
                               || settings.connectUnderReset != m_target.connectUnderReset;
    m_target = settings;
    if (targetChanged) m_level = -1;

    if (targetChanged && m_connected && !isBusy()) {
        stopPing();
        m_connected = false;
        emit disconnected();
    }
}

ChipMemoryMap JLinkEngine::queryMemoryMap(const QString& chipName, const QString& chipDescriptionPath) {
    return m_chipData->queryMemoryMap(chipName, chipDescriptionPath);
}

bool JLinkEngine::run(const QString& script, State state, const QString& action) {
    stopPing();
    if (!m_scratch.isValid()) {
        emit logMessage("Cannot create a temporary folder for the J-Link script.", EngineLogLevel::Error);
        QTimer::singleShot(0, this, [this]() { emit operationFinished(false, "No temporary folder."); });
        return false;
    }
    // Erasing and programming are followed through the log file the Commander writes while it
    // works: its output on the pipe only comes when it has finished.
    QString text = script;
    const bool followsLog = (state == State::Erasing || state == State::Programming);
    if (followsLog) {
        m_logFile = m_scratch.filePath("trace.log");
        QFile::remove(m_logFile);
        m_logPos = 0;
        m_logPending.clear();
        text = JLinkCommands::logScript(m_logFile) + script;
    }

    const QString scriptFile = m_scratch.filePath("command.jlink");
    QFile file(scriptFile);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        emit logMessage("Cannot write the J-Link script file.", EngineLogLevel::Error);
        QTimer::singleShot(0, this, [this]() { emit operationFinished(false, "Cannot write the script."); });
        return false;
    }
    file.write(text.toUtf8());
    file.close();

    m_state = state;
    m_cancelRequested = false;
    m_action = action;

    // Only these two need to know the chip; see JLinkCommands::arguments().
    const bool needsChip = state == State::Erasing || state == State::Programming;
    const QStringList args = JLinkCommands::arguments(m_target, needsChip ? m_target.chipName : m_core, scriptFile);
    emit operationStarted(action);
    emit logMessage(QString("[CMD] %1 %2").arg(m_commander, args.join(' ')), EngineLogLevel::Debug);
    m_process->start(m_commander, args);

    // Reading and verifying watch the pieces on disk, erasing and programming the log file.
    if (followsLog || state == State::Reading || state == State::Verifying) m_progressTimer->start();
    return true;
}

bool JLinkEngine::connectTarget(const QString& chipName, uint32_t speedKhz, const QString& probeId) {
    if (isBusy()) return false;

    TargetSettings settings = m_target;
    settings.chipName = chipName;
    settings.speedKhz = speedKhz;
    settings.probeId = probeId;
    configureTarget(settings);

    uint64_t ram = 0x20000000;
    if (const MemoryRegion* region = m_chipData->queryMemoryMap(chipName, m_target.chipDescriptionPath).firstRam()) {
        ram = region->start;
    }
    m_ramAddress = ram;
    m_level = -1;
    m_core = m_chipData->coreName(chipName, m_target.chipDescriptionPath);
    if (m_target.connectUnderReset) {
        emit logMessage("Connect under reset is not supported with the J-Link engine yet and is ignored.",
                        EngineLogLevel::Warning);
    }
    // Above the safe speed the connection also checks that reads are correct at that speed.
    const bool checkLink = m_target.speedKhz > static_cast<uint32_t>(JLinkCommands::kSafeSpeedKhz);
    return run(JLinkCommands::connectScript(ram, checkLink), State::Connecting,
               QString("Connecting to target: %1 (%2 kHz)").arg(chipName).arg(speedKhz));
}

void JLinkEngine::disconnectTarget() {
    stopPing();
    if (isBusy()) cancelCurrentOperation();
    m_connected = false;
    emit disconnected();
    emit logMessage("Target disconnected.", EngineLogLevel::Info);
}

void JLinkEngine::checkTargetConnection() {
    if (!m_connected || isBusy() || !m_scratch.isValid()) return;
    if (m_pingProcess->state() != QProcess::NotRunning) return;

    const QString scriptFile = m_scratch.filePath("ping.jlink");
    QFile file(scriptFile);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
    file.write(JLinkCommands::connectScript(m_ramAddress, false).toUtf8());
    file.close();

    m_pingIgnoreResult = false;
    m_pingProcess->start(m_commander, JLinkCommands::arguments(m_target, m_core, scriptFile));
}

void JLinkEngine::stopPing() {
    if (m_pingProcess && m_pingProcess->state() != QProcess::NotRunning) {
        m_pingIgnoreResult = true;
        m_pingProcess->kill();
        m_pingProcess->waitForFinished(500);
        m_pingIgnoreResult = false;
    }
}

void JLinkEngine::eraseTarget(bool) {
    if (isBusy()) return;

    const MemoryRegion* flash = m_chipData->queryMemoryMap(m_target.chipName, m_target.chipDescriptionPath).mainFlash();
    if (!flash) {
        emit logMessage("The flash size of this chip is unknown, so it cannot be erased.", EngineLogLevel::Error);
        QTimer::singleShot(0, this, [this]() { emit operationFinished(false, "Flash size unknown."); });
        return;
    }
    const QString action = "Erasing target chip (Chip Erase)...";
    whenOpen(action, [this, action, start = flash->start, end = flash->end()]() {
        m_logProgress.reset(true, end - start);
        run(JLinkCommands::eraseScript(start, end), State::Erasing, action);
    });
}

void JLinkEngine::runJob(State state, const QString& action, const std::function<void(JLinkProbe&)>& work,
                         const std::function<void(const QString& error)>& done) {
    stopPing();
    m_state = state;
    m_action = action;
    m_cancelRequested = false;
    const QStringList arguments = JLinkCommands::baseArguments(m_target, m_core);
    m_job = QThread::create([this, commander = m_commander, arguments, work, done]() {
        QString error;
        try {
            JLinkProbe probe(commander, arguments);
            work(probe);
            probe.flush();
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
            if (error.isEmpty()) error = "unknown error";
        }
        QMetaObject::invokeMethod(this, [this, done, error]() {
            m_job = nullptr;
            done(error);
        }, Qt::QueuedConnection);
    });
    connect(m_job, &QThread::finished, m_job, &QObject::deleteLater);
    m_job->start();
}

void JLinkEngine::whenOpen(const QString& action, const std::function<void()>& next) {
    const auto method = native::ReadProtection::forChip(m_target.chipName.toStdString());
    auto level = std::make_shared<int>(-1);
    runJob(State::Checking, action, [method, level](JLinkProbe& probe) {
        checkWires(probe);
        if (method && !method->worksWithoutCore()) *level = method->level(probe);
    }, [this, action, next, level](const QString& error) {
        m_level = *level;
        m_state = State::Idle;
        if (m_cancelRequested) {
            m_cancelRequested = false;
            emit logMessage("Operation cancelled by user.", EngineLogLevel::Warning);
            emit operationFinished(false, "Operation cancelled.");
            return;
        }
        if (error.isEmpty() && *level <= 0) {
            next();
            return;
        }
        if (error.isEmpty()) emit refusedAsLocked();
        conclude(State::Checking, false, error.isEmpty() ? QString(kLocked) : error, {});
    });
}

bool JLinkEngine::mayRead(const QString& action) {
    if (m_level <= 0) return true;
    emit logMessage(kLocked, EngineLogLevel::Error);
    QTimer::singleShot(0, this, [this, action]() {
        emit refusedAsLocked();
        emit operationFinished(false, action + " failed.");
    });
    return false;
}

void JLinkEngine::unlockTarget() { changeProtection(false); }
void JLinkEngine::lockTarget() { changeProtection(true); }

void JLinkEngine::changeProtection(bool lock) {
    if (isBusy()) return;

    const auto method = native::ReadProtection::forChip(m_target.chipName.toStdString());
    if (!method || method->worksWithoutCore()) {
        const QString reason = QString("No way to %1 %2 with a J-Link is known yet.").arg(lock ? "lock" : "unlock", m_target.chipName);
        emit logMessage(reason, EngineLogLevel::Error);
        QTimer::singleShot(0, this, [this, reason]() { emit operationFinished(false, reason); });
        return;
    }
    m_core = m_chipData->coreName(m_target.chipName, m_target.chipDescriptionPath);
    const QString action = lock ? "Setting read-out protection level 1..." : "Removing read-out protection (the flash will be erased)...";
    emit operationStarted(action);
    auto changed = std::make_shared<bool>(false);
    runJob(State::Protecting, action, [method, lock, changed](JLinkProbe& probe) {
        checkWires(probe);
        *changed = lock ? method->lock(probe) : method->unlock(probe);
        probe.flush();
        probe.resetAndRun();
        // Ask the chip: a board must never pass as locked when it is not.
        if (lock && !method->isLocked(probe)) {
            throw native::ProbeError(native::ProbeError::Kind::Flash, "The chip does not report the protection, so it may NOT be "
                                                                      "locked. Disconnect its power for a moment and try again.");
        }
    }, [this, lock, changed](const QString& error) {
        m_state = State::Idle;
        if (error.isEmpty()) {
            m_level = lock ? 1 : 0;
            emit logMessage(!*changed ? QString(lock ? "The chip is already read-protected; nothing was changed." : "The chip is not read-protected.")
                                      : QString(lock ? "Read protection level 1 is set. Disconnect the power of the board for a moment; the flash "
                                                       "cannot be read afterwards."
                                                     : "Unlocked. Disconnect the power of the board for a moment, then connect again."),
                            EngineLogLevel::Info);
        } else {
            m_level = -1;
        }
        conclude(State::Protecting, error.isEmpty(), error, {});
    });
}

// What can be locked is known to ColdHex's own engine, which is asked instead.
void JLinkEngine::requestCapabilities(const QString&) {}

void JLinkEngine::programFile(const QString& filePath, uint32_t baseAddress, bool) {
    if (isBusy()) return;

    // The Commander always verifies what it has written, so the verify flag changes nothing.
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    static const QStringList known = {"bin", "hex", "ihex", "elf", "axf", "out", "srec", "mot"};
    if (!known.contains(suffix)) {
        emit logMessage("The J-Link engine cannot write a ." + suffix + " file.", EngineLogLevel::Error);
        QTimer::singleShot(0, this, [this]() { emit operationFinished(false, "File type not supported."); });
        return;
    }
    const QString action = QString("Flashing: %1").arg(QFileInfo(filePath).fileName());
    whenOpen(action, [this, action, filePath, baseAddress, isBinary = suffix == "bin"]() {
        m_logProgress.reset(false, 0);
        run(JLinkCommands::loadScript(filePath, isBinary, baseAddress), State::Programming, action);
    });
}

void JLinkEngine::verifyFile(const QString& filePath, uint32_t baseAddress) {
    if (isBusy()) return;

    // The Commander can only compare a raw binary file, so other formats are converted first.
    // Gaps between the segments of an image count as erased bytes (0xFF).
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    HexParseResult image;
    if (suffix == "bin") {
        image = HexParser::analyzeBinFile(filePath, baseAddress);
    } else if (suffix == "hex" || suffix == "ihex") {
        image = HexParser::analyzeHexFile(filePath);
    } else if (suffix == "elf" || suffix == "axf") {
        image = HexParser::analyzeElfFile(filePath);
    }
    if (!image.success || image.data.isEmpty()) {
        const QString reason = image.errorMessage.isEmpty() ? QString("File type not supported.") : image.errorMessage;
        emit logMessage("Cannot verify " + QFileInfo(filePath).fileName() + ": " + reason, EngineLogLevel::Error);
        QTimer::singleShot(0, this, [this, reason]() { emit operationFinished(false, reason); });
        return;
    }

    if (!mayRead(QString("Verifying: %1").arg(QFileInfo(filePath).fileName()))) return;

    // The Commander's own compare command shows no progress and no address of a difference. So the
    // chip is read in pieces, like a read, and compared here with what the image says.
    clearReadJob();
    m_verifyImage = image.data;
    m_verifyBase = image.baseAddress;
    startReadingParts(m_verifyBase, static_cast<uint64_t>(m_verifyImage.size()), State::Verifying,
                      QString("Verifying: %1").arg(QFileInfo(filePath).fileName()));
}

// Starts a run that saves a memory area in pieces; the finished pieces show the progress.
void JLinkEngine::startReadingParts(uint64_t address, uint64_t byteCount, State state, const QString& action) {
    m_readBase = address;
    m_readRetries = 0;
    const int parts = JLinkCommands::partCount(byteCount, kReadChunk);
    for (int i = 0; i < parts; ++i) {
        m_readParts << m_scratch.filePath(QString("part%1.bin").arg(i));
        m_readPartSizes << static_cast<qint64>(std::min<uint64_t>(kReadChunk, byteCount - i * kReadChunk));
    }
    run(JLinkCommands::readScript(address, byteCount, kReadChunk, m_readParts), state, action);
}

void JLinkEngine::readMemory(uint64_t address, uint64_t byteCount, const QString& outputFile) {
    if (isBusy() || byteCount == 0) return;

    const QString action = QString("Reading %1 bytes from 0x%2").arg(byteCount).arg(address, 8, 16, QLatin1Char('0'));
    const MemoryRegion* flash = m_chipData->queryMemoryMap(m_target.chipName, m_target.chipDescriptionPath).mainFlash();
    const bool isFlash = !flash || (address < flash->end() && address + byteCount > flash->start);
    if (isFlash && !mayRead(action)) return;  // RAM can be read on a locked chip too
    clearReadJob();
    m_readOutput = outputFile;
    startReadingParts(address, byteCount, State::Reading, action);
}

void JLinkEngine::resetTarget(bool halt) {
    if (isBusy()) return;
    run(halt ? QString("r\nh\nexit\n") : JLinkCommands::resetScript(), State::Resetting, "Resetting target...");
}

void JLinkEngine::cancelCurrentOperation() {
    if (m_process->state() != QProcess::NotRunning) {
        m_cancelRequested = true;
        m_process->kill();
    } else if (m_state == State::Checking) {
        m_cancelRequested = true;  // the check takes a second or two; nothing is started after it
    }
}

void JLinkEngine::onProgressTick() {
    if (m_state == State::Erasing || m_state == State::Programming) {
        followLog();
        return;
    }
    if ((m_state != State::Reading && m_state != State::Verifying) || m_readParts.isEmpty()) return;

    // A piece is finished when its file has its full size.
    int finished = 0;
    for (int i = 0; i < m_readParts.size(); ++i) {
        if (QFileInfo(m_readParts.at(i)).size() == m_readPartSizes.at(i)) ++finished;
    }
    const int percent = std::min(99, finished * 100 / static_cast<int>(m_readParts.size()));
    const QString what = m_state == State::Verifying ? "Verifying" : "Reading";
    emit progressChanged(percent, QString("%1 %2%").arg(what).arg(percent));
}

// Reads what the Commander has added to its log file since the last look and turns it into progress.
void JLinkEngine::followLog() {
    QFile file(m_logFile);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(m_logPos)) return;
    const QByteArray added = file.readAll();
    m_logPos += added.size();
    m_logPending += added;

    int newline;
    while ((newline = m_logPending.indexOf('\n')) >= 0) {
        const QString line = QString::fromLocal8Bit(m_logPending.left(newline));
        m_logPending.remove(0, newline + 1);
        const JLinkLogProgress::Update update = m_logProgress.feed(line);
        if (update.changed) emit progressChanged(update.percent, update.text);
    }
}

// Compares the finished pieces of a verify with the image, and says where the first difference is.
bool JLinkEngine::compareVerifyParts(QString* error) {
    qint64 offset = 0;
    for (int i = 0; i < m_readParts.size(); ++i) {
        QFile part(m_readParts.at(i));
        if (!part.open(QIODevice::ReadOnly)) {
            *error = QString("Piece %1 of the read is missing.").arg(i + 1);
            return false;
        }
        const QByteArray found = part.readAll();
        if (found.size() != m_readPartSizes.at(i)) {
            *error = QString("Piece %1 of the read is incomplete.").arg(i + 1);
            return false;
        }
        const QByteArray expected = m_verifyImage.mid(static_cast<int>(offset), found.size());
        if (found != expected) {
            int at = 0;
            while (at < found.size() && found.at(at) == expected.at(at)) ++at;
            *error = QString("Verification failed at 0x%1: expected %2, found %3")
                         .arg(m_verifyBase + static_cast<uint64_t>(offset + at), 8, 16, QLatin1Char('0'))
                         .arg(static_cast<uchar>(expected.at(at)), 2, 16, QLatin1Char('0'))
                         .arg(static_cast<uchar>(found.at(at)), 2, 16, QLatin1Char('0'));
            return false;
        }
        offset += found.size();
    }
    return true;
}

void JLinkEngine::clearReadJob() {
    for (const QString& part : m_readParts) QFile::remove(part);
    m_readParts.clear();
    m_readPartSizes.clear();
    m_readOutput.clear();
}

// Joins the pieces of a finished read into the file the user chose.
bool JLinkEngine::joinReadParts(QString* error) {
    QFile out(m_readOutput);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = "Cannot create " + m_readOutput;
        return false;
    }
    for (int i = 0; i < m_readParts.size(); ++i) {
        QFile part(m_readParts.at(i));
        if (!part.open(QIODevice::ReadOnly)) {
            *error = QString("Piece %1 of the read is missing.").arg(i + 1);
            return false;
        }
        const QByteArray data = part.readAll();
        if (data.size() != m_readPartSizes.at(i) || out.write(data) != data.size()) {
            *error = QString("Piece %1 of the read is incomplete.").arg(i + 1);
            return false;
        }
    }
    return true;
}

void JLinkEngine::onFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    m_progressTimer->stop();
    const QString output = QString::fromLocal8Bit(m_process->readAll());
    const State done = m_state;
    m_state = State::Idle;

    if (m_cancelRequested) {
        m_cancelRequested = false;
        clearReadJob();
        emit logMessage("Operation cancelled by user.", EngineLogLevel::Warning);
        emit operationFinished(false, "Operation cancelled.");
        return;
    }

    JLinkCommands::Outcome outcome = JLinkCommands::analyze(exitCode, output);
    if (exitStatus != QProcess::NormalExit && outcome.ok) {
        outcome.ok = false;
        outcome.error = "The J-Link Commander crashed.";
    }
    // A read can stop in the middle, for example when the SEGGER clone warning blocks the link for
    // a while. The parts that are finished are kept; only the others are read again.
    if (!outcome.ok && (done == State::Reading || done == State::Verifying) && m_readRetries < kReadRetries
        && JLinkCommands::readFailedMidway(output)) {
        QList<int> missing;
        for (int i = 0; i < m_readParts.size(); ++i) {
            if (QFileInfo(m_readParts.at(i)).size() != m_readPartSizes.at(i)) {
                QFile::remove(m_readParts.at(i));
                missing << i;
            }
        }
        if (!missing.isEmpty() && missing.size() < m_readParts.size()) {
            ++m_readRetries;
            emit logMessage(QString("The read stopped at part %1 of %2 (the chip could not be read). Trying the "
                                    "remaining %3 parts again (%4 of %5)...")
                                .arg(missing.first() + 1).arg(m_readParts.size()).arg(missing.size())
                                .arg(m_readRetries).arg(kReadRetries),
                            EngineLogLevel::Warning);
            run(JLinkCommands::readPartsScript(m_readBase, kReadChunk, m_readParts, m_readPartSizes, missing),
                done, m_action);
            return;
        }
    }
    if (outcome.ok && done == State::Reading) {
        QString error;
        if (!joinReadParts(&error)) {
            outcome.ok = false;
            outcome.error = error;
        }
    }
    if (outcome.ok && done == State::Verifying) {
        QString error;
        if (!compareVerifyParts(&error)) {
            outcome.ok = false;
            outcome.error = error;
        }
    }
    if (done == State::Reading || done == State::Verifying) {
        clearReadJob();
        m_verifyImage.clear();
    }

    // After a success only the useful lines; after a failure everything, to find the cause.
    for (const QString& raw : output.split('\n')) {
        QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith("J-Link>")) continue;
        // The Commander draws a progress bar as text ("Erasing flash [000%]...[100%] Done."). The
        // status bar shows the progress, so only the name and the result are kept.
        if (line.contains("%]")) {
            line = line.left(line.indexOf('[')).trimmed() + (line.endsWith("Done.") ? " ... Done." : "");
        }
        if (!outcome.ok) {
            emit logMessage(line, line == outcome.error ? EngineLogLevel::Error : EngineLogLevel::Warning);
        } else if (isInteresting(line)) {
            emit logMessage(line, EngineLogLevel::Info);
        }
    }

    QString advice;
    if (!outcome.ok) {
        advice = JLinkCommands::advice(output);
        if (!advice.isEmpty()) emit logMessage(advice, EngineLogLevel::Warning);
    }

    if (done == State::Connecting && outcome.ok
        && JLinkCommands::linkCheck(output) == JLinkCommands::LinkCheck::Mismatch) {
        // No error is reported by such a probe: the data is simply wrong. Say it loudly.
        emit logMessage(QString("This J-Link returns different data at %1 kHz than at %2 kHz. At %1 kHz "
                                "reads can be wrong and writes can fail. Set the speed to %2 kHz.")
                            .arg(m_target.speedKhz).arg(JLinkCommands::kSafeSpeedKhz),
                        EngineLogLevel::Warning);
    }

    // A locked chip answers too. Ask for the protection before anybody works with the chip.
    const auto method = native::ReadProtection::forChip(m_target.chipName.toStdString());
    if (done == State::Connecting && outcome.ok && method && !method->worksWithoutCore()) {
        auto level = std::make_shared<int>(-1);
        runJob(State::Connecting, m_action, [method, level](JLinkProbe& probe) { *level = method->level(probe); },
               [this, level](const QString&) {  // an error here most likely means another chip than the selected one
            m_state = State::Idle;
            m_level = *level;
            conclude(State::Connecting, true, {}, {});
            if (*level >= 0) emit protectionDetected(*level);
        });
        return;
    }
    conclude(done, outcome.ok, outcome.error, advice);
}

void JLinkEngine::conclude(State done, bool ok, const QString& error, const QString& advice) {
    if (done == State::Connecting) {
        m_connected = ok;
        emit connected(ok, ok ? m_target.chipName : advice);
    } else if (!ok && m_connected && done != State::Checking && done != State::Protecting) {
        m_connected = false;
        emit disconnected();
    }

    const QString message = ok ? QString("%1 completed successfully.").arg(m_action) : QString("%1 failed (%2).").arg(m_action, error);
    emit progressChanged(ok ? 100 : 0, message);
    emit logMessage(message, ok ? EngineLogLevel::Success : EngineLogLevel::Error);
    emit operationFinished(ok, message);
}

void JLinkEngine::onPingFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    const QString output = QString::fromLocal8Bit(m_pingProcess->readAll());
    if (m_pingIgnoreResult || !m_connected || isBusy()) return;
    const JLinkCommands::Outcome outcome = JLinkCommands::analyze(exitCode, output);
    if (exitStatus == QProcess::NormalExit && outcome.ok) return;

    m_connected = false;
    emit logMessage("The target no longer answers. The connection is closed.", EngineLogLevel::Warning);
    emit disconnected();
}

void JLinkEngine::onErrorOccurred(QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart) return;

    m_progressTimer->stop();
    m_state = State::Idle;
    clearReadJob();
    const QString message = QString("Failed to start '%1'. Is SEGGER's J-Link software installed?").arg(m_commander);
    emit logMessage(message, EngineLogLevel::Error);
    if (m_connected) {
        m_connected = false;
        emit disconnected();
    }
    emit operationFinished(false, message);
}
