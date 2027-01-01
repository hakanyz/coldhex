#include "engine/ConnectionAdvice.h"
#include <QtTest>

class TestConnectionAdvice : public QObject {
    Q_OBJECT

private slots:
    void recognisesTargetNotAnswering() {
        const QString out =
            "Error: Connecting to the chip was unsuccessful.\n"
            "";
        const QString a = ConnectionAdvice::explain(out);
        QVERIFY(a.startsWith("The probe works, but the target does not answer."));
        QVERIFY(a.contains("GND"));
        QVERIFY(a.contains("SWDIO"));
        QVERIFY(a.contains("Connect under reset"));
    }

    void recognisesOtherCauses() {
        QVERIFY(ConnectionAdvice::explain("Error: chip is locked by read protection").contains("read-protected"));
        QVERIFY(ConnectionAdvice::explain("USB error: Access is denied").startsWith("The probe cannot be opened."));
    }

    void matchesCaseInsensitively() {
        QVERIFY(!ConnectionAdvice::explain("usb: ACCESS IS DENIED").isEmpty());
    }

    void unknownOutputGivesNothingAndGenericIsAvailable() {
        QVERIFY(ConnectionAdvice::explain("").isEmpty());
        QVERIFY(ConnectionAdvice::explain("some unrelated line").isEmpty());
        QVERIFY(ConnectionAdvice::generic().contains("Could not connect"));
    }
};

QTEST_GUILESS_MAIN(TestConnectionAdvice)
#include "tst_connectionadvice.moc"
