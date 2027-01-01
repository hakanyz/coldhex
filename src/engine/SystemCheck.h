#pragma once

#include "IProgrammerEngine.h"
#include "UsbScanner.h"
#include "native/UsbPipe.h"
#include <QList>
#include <QString>
#include <vector>

struct CheckItem {
    enum class Status { Ok, Info, Warning, Error };

    Status status = Status::Info;
    QString title;
    QString detail;
};

// Compares what the operating system sees with what the engine can use and explains the
// difference. Nothing is installed or changed; the user follows the advice.
class SystemCheck {
public:
    struct Input {
        QString probeRsPath;        // empty when probe-rs was not found
        QString probeRsVersion;     // e.g. "probe-rs 0.32.0", may be empty
        QList<UsbDevice> usbProbes; // probes the OS sees
        QList<ProbeInfo> engineProbes; // probes probe-rs sees
        bool windows = false;

        // With ColdHex's own engine probe-rs is not needed, and the fields above stay empty.
        bool nativeEngine = false;
        std::vector<native::ProbeDescription> attached;
        QString jlinkCommander;  // empty when SEGGER's software was not found
    };

    static QList<CheckItem> evaluate(const Input& input);

    // True when the user has something to fix (an error or warning, not just "no probe plugged in").
    static bool needsAttention(const QList<CheckItem>& items);

    // Gathers the real data from this machine (runs probe-rs and the USB scan).
    static Input gather(const QString& probeRsPath);
    // The same for ColdHex's own engine; starts no other program.
    static Input gatherNative(const QString& jlinkCommander);

private:
    static QList<CheckItem> evaluateNative(const Input& input);
};
