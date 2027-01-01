#include "SystemCheck.h"

namespace {

QString driverAdvice(const QString& family, bool windows) {
    if (!windows) {
        return "Install ColdHex's udev rules (the .deb package does this), then unplug and re-plug the probe "
               "and log out and in again. Your user must be allowed to access USB debug probes.";
    }
    if (family == "ST-Link") {
        return "Install the official ST-LINK USB driver from st.com (search for \"STSW-LINK009\"), then re-plug the probe.";
    }
    return "Re-plug the probe. CMSIS-DAP probes need no driver on Windows; if it is still missing, try another USB port or cable.";
}

}  // namespace

QList<CheckItem> SystemCheck::evaluate(const Input& in) {
    QList<CheckItem> items;
    items.append({CheckItem::Status::Ok, "ColdHex is ready", "It reaches ST-Link and CMSIS-DAP probes directly, without another program."});
    if (in.attached.empty()) {
        items.append({CheckItem::Status::Info, "No debug probe detected",
                      "Connect your ST-Link, J-Link or CMSIS-DAP probe with a USB cable."});
        return items;
    }

    for (const native::ProbeDescription& p : in.attached) {
        const QString id = QString("%1:%2").arg(p.vendorId, 4, 16, QLatin1Char('0')).arg(p.productId, 4, 16, QLatin1Char('0')).toUpper();
        const QString label = QString("%1 (%2)").arg(QString::fromStdString(p.name), id);
        const QString driver = p.driver.empty() ? QString("No driver is installed.") : "Current driver: " + QString::fromStdString(p.driver);

        if (p.family == native::ProbeFamily::JLink) {
            if (!in.jlinkCommander.isEmpty()) {
                items.append({CheckItem::Status::Ok, label + " ready", "ColdHex uses SEGGER's software for it: " + in.jlinkCommander});
            } else {
                items.append({CheckItem::Status::Warning, label + " needs SEGGER's software",
                              "Install the J-Link Software from segger.com, then start ColdHex again."});
            }
        } else if (p.forbidden) {
            items.append({CheckItem::Status::Warning, label + " may not be used by your user", driverAdvice(QString(), false)});
        } else if (!p.path.empty()) {
            items.append({CheckItem::Status::Ok, label + " ready", QString()});
        } else if (p.hid) {
            // Windows brings the driver along, so there is nothing to install.
            items.append({CheckItem::Status::Warning, label + " cannot be used",
                          "Unplug the probe and plug it in again."});
        } else {
            const bool stLink = p.family == native::ProbeFamily::StLink;
            items.append({CheckItem::Status::Warning, label + " cannot be used",
                          driver + "\n" + driverAdvice(stLink ? "ST-Link" : "CMSIS-DAP", in.windows)});
        }
    }
    return items;
}

SystemCheck::Input SystemCheck::gather(const QString& jlinkCommander) {
    Input in;
#ifdef Q_OS_WIN
    in.windows = true;
#endif
    in.jlinkCommander = jlinkCommander;
    in.attached = native::listAttachedProbes();
    return in;
}

bool SystemCheck::needsAttention(const QList<CheckItem>& items) {
    for (const CheckItem& item : items) {
        if (item.status == CheckItem::Status::Error || item.status == CheckItem::Status::Warning) return true;
    }
    return false;
}
