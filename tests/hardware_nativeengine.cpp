// Uses NativeEngine on a real board the way the window does, Lock and Unlock (level 1) included.
// It DESTROYS the content of the flash
// and writes the given file at the end. Not part of the automated tests.
//
//   hardware_nativeengine <chip> <VID:PID[:serial]> <firmware file> [speed in kHz] [--under-reset]
#include "engine/NativeEngine.h"
#include "core/HexParser.h"
#include "native/CmsisDapProbe.h"
#include "native/StLinkProbe.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>

namespace {

int failures = 0;

// Runs one operation, waits for its end and says what happened.
bool step(NativeEngine& engine, const char* title, bool wanted, const std::function<void()>& action) {
    QEventLoop loop;
    bool ok = false;
    int updates = 0, last = 0;
    bool backwards = false;
    QStringList problems;
    QObject context;
    QObject::connect(&engine, &IProgrammerEngine::operationFinished, &context, [&](bool success, const QString&) {
        ok = success;
        loop.quit();
    });
    QObject::connect(&engine, &IProgrammerEngine::progressChanged, &context, [&](int percent, const QString&) {
        ++updates;
        if (percent < last && percent != 0) backwards = true;
        last = percent;
    });
    QObject::connect(&engine, &IProgrammerEngine::logMessage, &context, [&](const QString& text, EngineLogLevel level) {
        if (level == EngineLogLevel::Error || level == EngineLogLevel::Warning || level == EngineLogLevel::Info) problems << text.section('\n', 0, 0);
    });
    QTimer::singleShot(180000, &loop, &QEventLoop::quit);
    QElapsedTimer timer;
    timer.start();
    action();
    loop.exec();
    const bool good = ok == wanted && !backwards && !engine.isBusy();
    if (!good) ++failures;
    std::printf("  %-34s %s  %.2f s, %d progress steps%s\n", title, good ? "ok" : "WRONG", double(timer.elapsed()) / 1000,
                updates, backwards ? ", progress went BACKWARDS" : "");
    for (const QString& p : problems) std::printf("      | %s\n", qPrintable(p));
    std::fflush(stdout);
    return good;
}

void check(const char* title, bool ok) {
    if (!ok) ++failures;
    std::printf("  %-34s %s\n", title, ok ? "ok" : "WRONG");
}

// Looks at the chip without changing it. 1 = halted, 0 = running, -1 = no answer.
int haltedNow(const QString& selector) {
    try {
        for (const native::ProbeDescription& p : native::listUsbProbes()) {
            if (!NativeEngine::selectorMatches(selector, p.vendorId, p.productId, QString::fromStdString(p.serial))) continue;
            std::unique_ptr<native::DebugProbe> probe;
            if (p.family == native::ProbeFamily::StLink) probe = std::make_unique<native::StLinkProbe>(native::openUsbPipe(p));
            else probe = std::make_unique<native::CmsisDapProbe>(native::openUsbPipe(p), p.name);
            native::ArmTarget target(*probe);
            return target.connect(native::ConnectMode::Normal).halted ? 1 : 0;
        }
    } catch (const native::ProbeError& e) {
        std::printf("      | %s\n", e.what());
    }
    return -1;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() < 4) {
        std::printf("usage: %s chip VID:PID[:serial] firmware [kHz] [--under-reset]\n", argv[0]);
        return 2;
    }
    TargetSettings settings;
    settings.chipName = args[1];
    settings.probeId = args[2];
    settings.speedKhz = args.value(4).toUInt() ? args.value(4).toUInt() : 4000;
    settings.connectUnderReset = args.contains("--under-reset");
    const QString firmware = args[3];

    NativeEngine engine({COLDHEX_RESOURCES "/targets", COLDHEX_RESOURCES "/chips"});
    engine.configureTarget(settings);
    std::printf("%s on %s at %u kHz%s\n", qPrintable(settings.chipName), qPrintable(settings.probeId), unsigned(settings.speedKhz),
                settings.connectUnderReset ? ", under reset" : "");

    if (!step(engine, "connect", true, [&] { engine.connectTarget(settings.chipName, settings.speedKhz, settings.probeId); })) return 1;
    check("shown as connected", engine.isConnected());
    for (int i = 0; i < 5; ++i) engine.checkTargetConnection();
    engine.waitUntilProbeIsFree();
    QCoreApplication::processEvents();
    check("still connected after checks", engine.isConnected());

    step(engine, "erase", true, [&] { engine.eraseTarget(); });
    step(engine, "verify an empty chip fails", false, [&] { engine.verifyFile(firmware, 0x08000000); });
    check("a difference does not disconnect", engine.isConnected());
    step(engine, "program and verify", true, [&] { engine.programFile(firmware, 0x08000000, true); });
    check("the chip waits (halted)", haltedNow(settings.probeId) == 1);
    step(engine, "reset", true, [&] { engine.resetTarget(); });
    check("the program runs", haltedNow(settings.probeId) == 0);
    step(engine, "verify", true, [&] { engine.verifyFile(firmware, 0x08000000); });

    QTemporaryDir dir;
    const QString readBack = dir.filePath("read.bin");
    step(engine, "read an odd range", true, [&] { engine.readMemory(0x08000001, 100001, readBack); });
    QFile file(readBack);
    check("the file was written", file.open(QIODevice::ReadOnly));
    std::vector<uint8_t> image(200000, 0xFF);
    for (const native::FirmwareSegment& s : NativeEngine::readFirmware(firmware, 0x08000000, nullptr)) {
        for (size_t i = 0; i < s.data.size(); ++i) {
            if (s.address + i - 0x08000000 < image.size()) image[s.address + i - 0x08000000] = s.data[i];
        }
    }
    check("it is what the file contains", file.readAll() == QByteArray(reinterpret_cast<const char*>(image.data()) + 1, 100001));

    QTimer::singleShot(700, &engine, [&] { engine.cancelCurrentOperation(); });
    step(engine, "cancel while erasing", false, [&] { engine.eraseTarget(); });
    step(engine, "works after a cancel", true, [&] { engine.programFile(firmware, 0x08000000, true); });
    step(engine, "reset", true, [&] { engine.resetTarget(); });

    int level = -1;
    QObject::connect(&engine, &IProgrammerEngine::protectionDetected, &engine, [&](int l) { level = l; });
    const auto connectNow = [&] { engine.connectTarget(settings.chipName, settings.speedKhz, settings.probeId); };
    step(engine, "connect: not locked", true, connectNow);
    check("level 0 is reported", level == 0);
    step(engine, "lock", true, [&] { engine.lockTarget(); });
    step(engine, "connect: locked", true, connectNow);
    check("level 1 is reported", level == 1);
    step(engine, "lock again changes nothing", true, [&] { engine.lockTarget(); });
    step(engine, "read flash is refused", false, [&] { engine.readMemory(0x08000000, 4096, readBack); });
    step(engine, "read RAM works", true, [&] { engine.readMemory(0x20000000, 4096, readBack); });
    step(engine, "erase is refused", false, [&] { engine.eraseTarget(); });
    step(engine, "program is refused", false, [&] { engine.programFile(firmware, 0x08000000, true); });
    check("still connected", engine.isConnected());
    step(engine, "unlock", true, [&] { engine.unlockTarget(); });
    step(engine, "connect: open again", true, connectNow);
    check("level 0 is reported", level == 0);
    step(engine, "the flash was erased", false, [&] { engine.verifyFile(firmware, 0x08000000); });
    step(engine, "program and verify", true, [&] { engine.programFile(firmware, 0x08000000, true); });
    step(engine, "reset", true, [&] { engine.resetTarget(); });

    settings.chipName = "NOTACHIP";
    engine.configureTarget(settings);
    check("another chip disconnects", !engine.isConnected());
    step(engine, "erase an unknown chip fails", false, [&] { engine.eraseTarget(); });
    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
