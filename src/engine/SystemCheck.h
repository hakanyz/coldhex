#pragma once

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
        bool windows = false;
        std::vector<native::ProbeDescription> attached;  // every probe the system sees
        QString jlinkCommander;                          // empty when SEGGER's software was not found
    };

    static QList<CheckItem> evaluate(const Input& input);

    // True when the user has something to fix (an error or warning, not just "no probe plugged in").
    static bool needsAttention(const QList<CheckItem>& items);

    // Gathers the real data from this machine. Starts no other program.
    static Input gather(const QString& jlinkCommander);
};
