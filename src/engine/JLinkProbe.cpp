#include "JLinkProbe.h"
#include "JLinkCommands.h"
#include <QFile>
#include <QProcess>
#include <QRegularExpression>

using native::ProbeError;

namespace {

constexpr int kTimeoutMs = 30000;

QString hex(quint32 value, int digits = 8) {
    return QString("0x%1").arg(value, digits, 16, QLatin1Char('0'));
}

}  // namespace

JLinkProbe::JLinkProbe(const QString& commander, const QStringList& arguments)
    : m_commander(commander), m_arguments(arguments)
{
}

JLinkProbe::~JLinkProbe() {
    try {
        flush();
    } catch (const ProbeError&) {
        // Nobody is left to hear about it.
    }
}

void JLinkProbe::unsupported() {
    throw ProbeError(ProbeError::Kind::Unsupported, "this is not possible with a J-Link; use an ST-Link or a CMSIS-DAP probe");
}

QList<quint32> JLinkProbe::wordsIn(const QString& output) {
    static const QRegularExpression line(R"(^[0-9A-Fa-f]{8}\s*=\s*((?:[0-9A-Fa-f]{8}\s*)+)$)");
    QList<quint32> words;
    for (const QString& raw : output.split('\n')) {
        const QRegularExpressionMatch m = line.match(raw.trimmed());
        if (!m.hasMatch()) continue;
        for (const QString& word : m.captured(1).simplified().split(' ')) words.append(word.toUInt(nullptr, 16));
    }
    return words;
}

QString JLinkProbe::execute(const QStringList& commands) {
    const QString script = m_folder.filePath("probe.jlink");
    QFile file(script);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        throw ProbeError(ProbeError::Kind::Usb, "cannot write the script for the J-Link");
    }
    // The program must not get in the way. It runs on by itself when the Commander has ended.
    file.write(("h\n" + commands.join('\n') + "\nexit\n").toUtf8());
    file.close();

    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(m_commander, m_arguments + QStringList{"-CommanderScript", script});
    if (!process.waitForStarted(5000)) throw ProbeError(ProbeError::Kind::Usb, "SEGGER's J-Link Commander could not be started");
    if (!process.waitForFinished(kTimeoutMs)) {
        process.kill();
        process.waitForFinished(1000);
        throw ProbeError(ProbeError::Kind::Timeout, "the J-Link did not answer in time");
    }
    const QString output = QString::fromLocal8Bit(process.readAll());
    const JLinkCommands::Outcome outcome = JLinkCommands::analyze(process.exitCode(), output);
    if (!outcome.ok) throw ProbeError(ProbeError::Kind::NoTarget, outcome.error.toStdString());
    return output;
}

void JLinkProbe::readMemory(uint32_t address, uint32_t* words, size_t count) {
    QStringList commands = m_waiting;
    m_waiting.clear();
    commands << QString("mem32 %1, %2").arg(hex(address), QString::number(count, 16));
    const QList<quint32> values = wordsIn(execute(commands));
    if (size_t(values.size()) != count) throw ProbeError(ProbeError::Kind::Protocol, "the J-Link returned fewer values than asked for");
    std::copy(values.begin(), values.end(), words);
}

void JLinkProbe::writeMemory(uint32_t address, const uint32_t* words, size_t count) {
    for (size_t i = 0; i < count; ++i) m_waiting << QString("w4 %1, %2").arg(hex(address + uint32_t(4 * i)), hex(words[i]));
}

void JLinkProbe::writeHalfword(uint32_t address, uint16_t value) {
    m_waiting << QString("w2 %1, %2").arg(hex(address), hex(value, 4));
}

void JLinkProbe::flush() {
    if (m_waiting.isEmpty()) return;
    const QStringList commands = m_waiting;
    m_waiting.clear();
    execute(commands);
}

void JLinkProbe::resetAndRun() {
    m_waiting << "r" << "g";
    flush();
}
