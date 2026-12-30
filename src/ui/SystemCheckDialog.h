#pragma once

#include "engine/SystemCheck.h"
#include <QDialog>
#include <functional>

class QTextBrowser;

// Shows what ColdHex found on this computer (engine, USB probes, drivers) and what to do
// about problems. It never changes the system.
class SystemCheckDialog : public QDialog {
    Q_OBJECT

public:
    // `gather` collects the data; "Check Again" calls it once more.
    explicit SystemCheckDialog(std::function<SystemCheck::Input()> gather, QWidget* parent = nullptr);

    // Runs the check and fills the dialog. Returns true when something needs the user's attention.
    // The check waits for other programs, so it is slow: it freezes the window while it runs.
    bool runCheck();

    // Fills the dialog from a check that was made elsewhere (for example in another thread).
    bool showResult(const SystemCheck::Input& input);

private:
    static QString toHtml(const QList<CheckItem>& items);

    std::function<SystemCheck::Input()> m_gather;
    QTextBrowser* m_view = nullptr;
};
