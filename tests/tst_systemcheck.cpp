#include "engine/SystemCheck.h"
#include <QtTest>

namespace {

QString allText(const QList<CheckItem>& items) {
    QString t;
    for (const CheckItem& i : items) t += i.title + "\n" + i.detail + "\n";
    return t;
}

}  // namespace

class TestSystemCheck : public QObject {
    Q_OBJECT

    static native::ProbeDescription attached(native::ProbeFamily family, const char* path, const char* driver, bool hid = false) {
        return {family, 0x0483, 0x3748, "", "Some Probe", path, driver, hid};
    }

private slots:
    void noOtherProgramIsNeeded() {
        using native::ProbeFamily;
        SystemCheck::Input in;
        in.windows = true;
        QVERIFY(!SystemCheck::needsAttention(SystemCheck::evaluate(in)));  // no probe is no problem

        in.attached = {attached(ProbeFamily::StLink, "path", "WINUSB"), attached(ProbeFamily::CmsisDap, "path", "WINUSB")};
        QVERIFY(!SystemCheck::needsAttention(SystemCheck::evaluate(in)));

        in.attached = {attached(ProbeFamily::StLink, "", "")};
        QVERIFY(SystemCheck::needsAttention(SystemCheck::evaluate(in)));
        QVERIFY(allText(SystemCheck::evaluate(in)).contains("STSW-LINK009"));

        in.attached = {attached(ProbeFamily::CmsisDap, "", "HIDUSB", true)};
        QVERIFY(SystemCheck::needsAttention(SystemCheck::evaluate(in)));
        in.attached = {attached(ProbeFamily::CmsisDap, "path", "HIDUSB", true)};  // CMSIS-DAP v1
        QVERIFY(!SystemCheck::needsAttention(SystemCheck::evaluate(in)));

        native::ProbeDescription closed = attached(ProbeFamily::StLink, "path", "");  // Linux without the udev rules
        closed.forbidden = true;
        in.attached = {closed};
        QVERIFY(SystemCheck::needsAttention(SystemCheck::evaluate(in)));
        QVERIFY(allText(SystemCheck::evaluate(in)).contains("udev"));

        in.attached = {attached(ProbeFamily::JLink, "", "JLINKARM")};
        QVERIFY(SystemCheck::needsAttention(SystemCheck::evaluate(in)));
        in.jlinkCommander = "C:/JLink.exe";
        QVERIFY(!SystemCheck::needsAttention(SystemCheck::evaluate(in)));
    }

    void saysWhatIsPluggedIn() {
        SystemCheck::Input in;
        QVERIFY(allText(SystemCheck::evaluate(in)).contains("No debug probe detected"));
        in.attached = {attached(native::ProbeFamily::StLink, "path", "WINUSB")};
        QVERIFY(allText(SystemCheck::evaluate(in)).contains("Some Probe (0483:3748) ready"));
    }

    void aJLinkNeedsSeggersSoftware() {
        SystemCheck::Input in;
        in.attached = {attached(native::ProbeFamily::JLink, "", "JLINKARM")};
        QVERIFY(allText(SystemCheck::evaluate(in)).contains("segger.com"));
    }
};

QTEST_GUILESS_MAIN(TestSystemCheck)
#include "tst_systemcheck.moc"
