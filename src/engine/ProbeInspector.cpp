#include "ProbeInspector.h"
#include "JLinkCommands.h"
#include <QRegularExpression>
#include <QTimer>

namespace ProbeInspect {

namespace {

// First capture group of `pattern` in `text`, or an empty string.
QString capture(const QString& text, const char* pattern) {
    const QRegularExpressionMatch m =
        QRegularExpression(pattern, QRegularExpression::MultilineOption).match(text);
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

}  // namespace

bool parseJLinkBanner(const QString& output, ProbeDetails* details) {
    // "Firmware: J-Link V9 compiled May  7 2021 16:26:12"
    const QString firmware = capture(output, R"(^Firmware:\s*(.+)$)");
    if (firmware.isEmpty()) return false;

    const int compiled = firmware.indexOf(" compiled ");
    details->name = compiled > 0 ? firmware.left(compiled) : firmware;
    details->firmware = compiled > 0 ? firmware.mid(compiled + 10) : QString();
    details->hardware = capture(output, R"(^Hardware version:\s*(.+)$)");
    details->serial = capture(output, R"(^S/N:\s*(\S+))");

    const QString volt = capture(output, R"(VTref\s*=\s*([0-9.]+)\s*V)");
    bool ok = false;
    const double v = volt.toDouble(&ok);
    details->voltage = ok ? v : -1;
    return true;
}

QString describe(const ProbeDetails& d) {
    QStringList parts{d.name.isEmpty() ? QString("unknown probe") : d.name};
    if (!d.hardware.isEmpty()) parts << "hardware " + d.hardware;
    if (!d.serial.isEmpty()) parts << "S/N " + d.serial;
    if (!d.firmware.isEmpty()) parts << "firmware " + d.firmware;
    if (!d.hasVoltage()) {
        parts << "target voltage not reported by this probe";
    } else if (d.voltage < 1.0) {
        parts << QString("target voltage %1 V (no target power on VTref)").arg(d.voltage, 0, 'f', 2);
    } else {
        parts << QString("target voltage %1 V").arg(d.voltage, 0, 'f', 2);
    }
    return parts.join(" | ");
}

}  // namespace ProbeInspect

ProbeInspector::ProbeInspector(QObject* parent) : QObject(parent), m_timeout(new QTimer(this)) {
    m_timeout->setSingleShot(true);
    connect(m_timeout, &QTimer::timeout, this, &ProbeInspector::onTimeout);
}

void ProbeInspector::inspect(const QString& selector, const QString& commanderPath) {
    m_queue.append({selector, commanderPath});
    if (!m_busy) startNext();
}

void ProbeInspector::startNext() {
    if (m_queue.isEmpty()) return;
    m_current = m_queue.takeFirst();
    m_busy = true;
    m_done = false;

    if (m_current.commander.isEmpty()) {
        // complete() would start the next job from inside this call: let the caller finish first.
        QTimer::singleShot(0, this, [this]() { complete(false, "SEGGER's J-Link software is not installed (segger.com)"); });
        m_process = nullptr;
        return;
    }

    QStringList args{"-NoGui", "1"};
    const QString serial = JLinkCommands::serialOf(m_current.selector);
    if (!serial.isEmpty()) args << "-SelectEmuBySN" << serial;

    m_process = new QProcess(this);
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::finished, this, &ProbeInspector::onProcessFinished);
    connect(m_process, &QProcess::errorOccurred, this, &ProbeInspector::onProcessError);
    m_process->start(m_current.commander, args);
    // Without a device the Commander stays at its prompt: ask it to leave.
    m_process->write("exit\n");
    m_process->closeWriteChannel();
    m_timeout->start(15000);
}

void ProbeInspector::onProcessFinished(int exitCode, QProcess::ExitStatus status) {
    if (m_done) return;
    const QString output = QString::fromLocal8Bit(m_process->readAll());
    ProbeDetails details;
    if (ProbeInspect::parseJLinkBanner(output, &details)) {
        m_details = details;
        complete(true, QString());
        return;
    }

    QString reason = output.trimmed().section('\n', -1).trimmed();
    if (reason.isEmpty()) reason = QString("no answer (exit code %1%2)").arg(exitCode).arg(status == QProcess::CrashExit ? ", crashed" : "");
    complete(false, reason);
}

void ProbeInspector::onProcessError(QProcess::ProcessError error) {
    if (m_done || error != QProcess::FailedToStart) return;  // other errors end in finished()
    complete(false, "the program could not be started");
}

void ProbeInspector::onTimeout() {
    if (m_done) return;
    if (m_process) m_process->kill();
    complete(false, "no answer within 15 seconds (is another program using the probe?)");
}

void ProbeInspector::complete(bool ok, const QString& error) {
    if (m_done) return;
    m_done = true;
    m_timeout->stop();
    const ProbeDetails details = ok ? m_details : ProbeDetails();
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    const QString selector = m_current.selector;
    m_busy = false;
    emit finished(selector, details, ok, error);
    startNext();
}
