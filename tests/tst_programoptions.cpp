#include "ui/ProgramOptions.h"
#include <QAction>
#include <QMainWindow>
#include <QMenu>
#include <QSignalSpy>
#include <QToolBar>
#include <QToolButton>
#include <QtTest>

class TestProgramOptions : public QObject {
    Q_OBJECT

    struct Window {
        QMainWindow window;
        QToolBar* bar = window.addToolBar("bar");
        QAction* program = bar->addAction("Program");
        ProgramOptions options{bar, program, &window};
        QAction* verify() const { return options.menu()->actions().at(1); }
        QAction* lock() const { return options.menu()->actions().at(2); }
    };

private slots:
    void startsWithTheUsualOptionsAndNoLock() {
        Window w;
        QVERIFY(w.options.eraseFirst() && w.options.verify() && w.options.resetAfterwards());
        QVERIFY(!w.options.lock());
        QVERIFY(!w.program->toolTip().contains("LOCK"));
    }

    void theButtonHasTheMenuAndStillPrograms() {
        Window w;
        auto* button = qobject_cast<QToolButton*>(w.bar->widgetForAction(w.program));
        QCOMPARE(button->menu(), w.options.menu());
        QCOMPARE(button->popupMode(), QToolButton::MenuButtonPopup);
        QSignalSpy spy(w.program, &QAction::triggered);
        button->click();
        QCOMPARE(spy.count(), 1);
    }

    void lockingAlwaysVerifiesAndGivesTheChoiceBack() {
        Window w;
        w.verify()->trigger();
        QVERIFY(!w.options.verify());
        w.lock()->trigger();
        QVERIFY(w.verify()->isChecked());
        QVERIFY(!w.verify()->isEnabled());
        QVERIFY(!w.options.verify());  // what is stored stays the choice of the user
        QVERIFY(w.program->toolTip().contains("verify, LOCK"));
        w.lock()->trigger();
        QVERIFY(w.verify()->isEnabled());
        QVERIFY(!w.verify()->isChecked());
    }

    void setTellsOnceAndShowsEverything() {
        Window w;
        QSignalSpy changed(&w.options, &ProgramOptions::changed);
        w.options.set(false, false, true, false);
        QCOMPARE(changed.count(), 1);
        QVERIFY(!w.options.eraseFirst() && !w.options.verify() && w.options.lock() && !w.options.resetAfterwards());
    }

    void anOptionThatIsOnCanBeSwitchedOffForAnotherChip() {
        Window w;
        w.options.setLockAvailable(false, "no method");
        QVERIFY(!w.lock()->isEnabled());
        w.options.setLockAvailable(true, {});
        w.lock()->trigger();
        w.options.setLockAvailable(false, "no method");
        QVERIFY(w.lock()->isEnabled());
        QCOMPARE(w.lock()->toolTip(), QString("no method"));
        w.lock()->trigger();
        QVERIFY(!w.options.lock());
        QVERIFY(!w.lock()->isEnabled());
    }

    void theMenuStaysOpenWhileOptionsAreTicked() {
        Window w;
        w.window.show();
        QMenu* menu = w.options.menu();
        menu->popup(QPoint(10, 10));
        QTRY_VERIFY(menu->isVisible());
        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, menu->actionGeometry(w.lock()).center());
        QVERIFY(w.options.lock());
        QVERIFY(menu->isVisible());
        menu->close();
    }
};

QTEST_MAIN(TestProgramOptions)
#include "tst_programoptions.moc"
