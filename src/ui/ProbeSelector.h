#pragma once

#include "engine/IProgrammerEngine.h"
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

class QAbstractNativeEventFilter;
class QComboBox;
class QTimer;
class QWidget;

// The probe box. It shows the debug probes that are plugged in and keeps the list current: it looks
// again when USB devices come and go (Windows reports this itself, on Linux /sys/bus/usb is
// watched), when the window is activated, and now and then as a safety net.
class ProbeSelector : public QObject {
    Q_OBJECT

public:
    // `isBusy` tells whether an operation is running; the list is not refreshed meanwhile.
    ProbeSelector(QWidget* window, QComboBox* probeBox, IProgrammerEngine* engine, std::function<bool()> isBusy);
    ~ProbeSelector() override;

    // Looks for probes now. `verbose` writes the result to the console even when nothing changed.
    void refresh(bool verbose);

    // VID:PID[:serial] of the selected probe; empty means any.
    QString selector() const;
    // The probe to remember for the next start, also while it is not plugged in.
    QString label() const;
    // Selects this probe, now or as soon as it is found.
    void restore(const QString& label);
    // The user works with the selected probe: stay with it when others come and go.
    void keepSelected();

signals:
    void message(const QString& level, const QString& text);
    void status(const QString& text, int timeoutMs);
    // Every successful look at the probes, with the VID:PID[:serial] of each one found.
    void probesListed(const QStringList& selectors);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onProbeListReady(bool success, const QList<ProbeInfo>& probes, const QString& error);

private:
    int findProbe(const QString& label) const;
    void scheduleRefresh();
    void onTimer();

    QWidget* m_window;
    QComboBox* m_box;
    IProgrammerEngine* m_engine;
    std::function<bool()> m_isBusy;

    QTimer* m_timer = nullptr;
    QAbstractNativeEventFilter* m_deviceFilter = nullptr;
    bool m_verbose = false;
    bool m_listSeen = false;
    bool m_lastError = false;
    bool m_refreshPending = false;
    QString m_wanted;  // label of the probe the user chose or used last
    QStringList m_lastKeys;
    QStringList m_lastUsbKeys;
    int m_safetyTick = 0;
};
