#include "MockEngine.h"
#include "ui/ProbeSelector.h"
#include <QComboBox>
#include <QSignalSpy>
#include <QWidget>
#include <QtTest>

// With several probes plugged in, the wrong one means the wrong board gets erased.
class TestProbeSelector : public QObject {
    Q_OBJECT

    static ProbeInfo probe(const QString& name, const QString& vid, const QString& pid, const QString& serial) {
        ProbeInfo p;
        p.displayName = name;
        p.vendorId = vid;
        p.productId = pid;
        p.serialNumber = serial;
        return p;
    }
    const ProbeInfo m_dap = probe("CMSIS-DAP", "36B7", "0204", "0123");
    const ProbeInfo m_stlink = probe("STLink V2-1", "0483", "374B", "066C");
    const ProbeInfo m_other = probe("STLink V2-1", "0483", "374B", "0777");

    struct Window {
        QWidget window;
        QComboBox box{&window};
        MockEngine engine;
        ProbeSelector selector{&window, &box, &engine, [] { return false; }};
        void plugged(const QList<ProbeInfo>& probes) {
            engine.probes = probes;
            selector.refresh(false);
        }
    };

private slots:
    void theProbeOfTheLastTimeIsSelectedAgain() {
        Window w;  // starts without any probe, as the program does
        w.selector.restore("STLink V2-1 [0483:374B:066C]");
        w.plugged({m_dap, m_other, m_stlink});
        QCOMPARE(w.selector.selector(), m_stlink.selector());
    }

    void aMissingProbeIsReportedAndNotForgotten() {
        Window w;
        w.selector.restore("STLink V2-1 [0483:374B:066C]");
        QSignalSpy messages(&w.selector, &ProbeSelector::message);
        w.plugged({m_dap});
        QCOMPARE(w.selector.selector(), m_dap.selector());
        bool told = false;
        for (const QList<QVariant>& m : messages) told = told || m.at(1).toString().contains("not plugged in");
        QVERIFY(told);
        QCOMPARE(w.selector.label(), QString("STLink V2-1 [0483:374B:066C]"));
        w.plugged({m_dap, m_stlink});
        QCOMPARE(w.selector.selector(), m_stlink.selector());
    }

    void theChoiceOfTheUserComesBackAfterReplugging() {
        Window w;
        w.plugged({m_dap, m_stlink});
        w.box.setCurrentIndex(1);
        emit w.box.activated(1);  // what a click in the list does
        w.plugged({m_dap});
        w.plugged({m_dap, m_stlink});
        QCOMPARE(w.selector.selector(), m_stlink.selector());
    }

    void aProbeInUseIsNotLeftForAnOlderOne() {
        Window w;
        w.selector.restore("STLink V2-1 [0483:374B:066C]");
        w.plugged({m_dap});
        w.selector.keepSelected();  // connected with it
        w.plugged({m_dap, m_stlink});
        QCOMPARE(w.selector.selector(), m_dap.selector());
    }

    void withoutAnyHistoryTheFirstProbeIsTaken() {
        Window w;
        w.selector.restore("(no probe detected)");  // what older versions stored
        w.plugged({m_dap, m_stlink});
        QCOMPARE(w.selector.selector(), m_dap.selector());
    }
};

QTEST_MAIN(TestProbeSelector)
#include "tst_probeselector.moc"
