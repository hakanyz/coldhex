#include "ProgramOptions.h"
#include <QAction>
#include <QIcon>
#include <QMenu>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QToolBar>
#include <QToolButton>

namespace {

// Stays open while options are ticked, so several can be changed in one go.
class OptionsMenu : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override {
        QAction* action = actionAt(event->pos());
        if (action && action->isCheckable()) {
            if (action->isEnabled()) action->trigger();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }
};

}  // namespace

ProgramOptions::ProgramOptions(QToolBar* toolBar, QAction* program, QObject* parent)
    : QObject(parent), m_program(program), m_menu(new OptionsMenu(toolBar))
{
    m_menu->setToolTipsVisible(true);
    const auto add = [this](const QString& text, bool on) {
        QAction* action = m_menu->addAction(text);
        action->setCheckable(true);
        action->setChecked(on);
        return action;
    };
    // In the order in which Program does them.
    m_erase = add("Erase chip before programming", true);
    m_verify = add("Verify after programming", true);
    m_lock = add("Lock after programming", false);
    m_reset = add("Reset and run after programming", true);

    if (auto* button = qobject_cast<QToolButton*>(toolBar->widgetForAction(program))) {
        button->setMenu(m_menu);
        button->setPopupMode(QToolButton::MenuButtonPopup);
        // The arrow of the style is only a few pixels wide.
        button->setStyleSheet("QToolButton { padding-right: 24px; } QToolButton::menu-button { width: 20px; }");
    }

    connect(m_verify, &QAction::toggled, this, [this](bool on) { m_verifyWanted = on; });
    for (QAction* action : {m_erase, m_verify, m_lock, m_reset}) {
        connect(action, &QAction::toggled, this, [this]() {
            update();
            emit changed();
        });
    }
    update();
}

bool ProgramOptions::eraseFirst() const { return m_erase->isChecked(); }
bool ProgramOptions::lock() const { return m_lock->isChecked(); }
bool ProgramOptions::resetAfterwards() const { return m_reset->isChecked(); }

void ProgramOptions::set(bool eraseFirst, bool verify, bool lock, bool resetAfterwards) {
    {
        const QSignalBlocker blockErase(m_erase), blockLock(m_lock), blockReset(m_reset);
        m_erase->setChecked(eraseFirst);
        m_lock->setChecked(lock);
        m_reset->setChecked(resetAfterwards);
    }
    m_verifyWanted = verify;
    update();
    emit changed();
}

void ProgramOptions::setLockAvailable(bool available, const QString& reason) {
    m_lockAvailable = available;
    m_lockReason = reason;
    update();
}

void ProgramOptions::update() {
    const bool locks = m_lock->isChecked();
    {
        // Shown as on while the chip gets locked: nothing can be compared after that.
        const QSignalBlocker block(m_verify);
        m_verify->setChecked(m_verifyWanted || locks);
        m_verify->setEnabled(!locks);
    }
    m_verify->setToolTip(locks ? "Always done before the chip is locked" : "Compare the chip with the files after writing");
    m_lock->setEnabled(m_lockAvailable || locks);
    m_lock->setToolTip(m_lockAvailable ? "Set read-out protection level 1, only after the files were verified.\n"
                                         "Unlock removes it again and erases the flash."
                                       : m_lockReason);

    QStringList steps;
    if (m_erase->isChecked()) steps << "erase";
    steps << "write";
    if (m_verify->isChecked()) steps << "verify";
    if (locks) steps << "LOCK";
    if (m_reset->isChecked()) steps << "reset and run";
    m_program->setToolTip("Program: " + steps.join(", "));
    m_program->setIcon(QIcon(locks ? ":/icons/toolbar/program-lock.svg" : ":/icons/toolbar/program.svg"));
}
