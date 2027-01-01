#pragma once

#include <QObject>

class QAction;
class QMenu;
class QToolBar;

// The menu behind the arrow of the Program button: what Program does besides writing the files.
// The button itself shows a small lock while Program also locks the chip, so nobody locks a board
// without knowing.
class ProgramOptions : public QObject {
    Q_OBJECT

public:
    ProgramOptions(QToolBar* toolBar, QAction* program, QObject* parent);

    bool eraseFirst() const;
    bool verify() const { return m_verifyWanted; }  // as chosen; a locked chip is always verified first
    bool lock() const;
    bool resetAfterwards() const;
    void set(bool eraseFirst, bool verify, bool lock, bool resetAfterwards);

    // `reason` explains why the chip cannot be locked. An option that is already on can still be
    // switched off then.
    void setLockAvailable(bool available, const QString& reason);
    bool isLockAvailable() const { return m_lockAvailable; }

    QMenu* menu() const { return m_menu; }

signals:
    void changed();

private:
    void update();

    QAction* m_program;
    QMenu* m_menu;
    QAction* m_erase;
    QAction* m_verify;
    QAction* m_lock;
    QAction* m_reset;
    bool m_verifyWanted = true;
    bool m_lockAvailable = true;
    QString m_lockReason;
};
