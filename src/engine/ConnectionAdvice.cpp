#include "ConnectionAdvice.h"
#include <QStringList>

namespace {

bool has(const QString& text, const char* needle) {
    return text.contains(QLatin1String(needle), Qt::CaseInsensitive);
}

QString advice(const QString& title, const QStringList& hints) {
    QString out = title;
    for (const QString& h : hints) out += "\n- " + h;
    return out;
}

}  // namespace

QString ConnectionAdvice::explain(const QString& out) {
    if (has(out, "Connecting to the chip was unsuccessful")) {
        return advice("The probe works, but the target does not answer.",
                      {"GND of the probe and the board must be connected.",
                       "SWDIO and SWCLK must go to the matching pins (they are easy to swap).",
                       "The board needs power; 3V3 of the probe is only a voltage reference for the target.",
                       "Try \"Connect under reset\" and connect NRST if the program on the chip disables the debug pins.",
                       "Lower the speed, and check the chip choice."});
    }

    if (has(out, "read protection") || has(out, "readout protection") || has(out, "locked") || has(out, "erase_all")) {
        return advice("The chip may be read-protected.",
                      {"Debug access is blocked by the protection setting of the chip.",
                       "Use Unlock to remove the protection; the chip erases its whole flash while it does so."});
    }

    if (has(out, "access is denied") || has(out, "permission denied") || has(out, "libusb")) {
        return advice("The probe cannot be opened.",
                      {"Another program may be using it; close ST-LINK Utility, STM32CubeProgrammer and IDEs.",
                       "Windows: install the probe's USB driver. Linux: install the udev rules and re-plug the probe."});
    }

    return {};
}

QString ConnectionAdvice::generic() {
    return advice("Could not connect to the target.",
                  {"Check the cables (GND, SWDIO, SWCLK) and the power of the board.",
                   "Try \"Connect under reset\" or a lower speed.",
                   "The log shows what the chip answered."});
}
