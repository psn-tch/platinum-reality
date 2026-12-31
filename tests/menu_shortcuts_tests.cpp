#include "finder/menu_shortcuts.hpp"
#include <QAction>
#include <algorithm>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

class MenuShortcutsTests final : public QObject
{
    Q_OBJECT
  private slots:
    void defaultsAreThe922FindersKeys()
    {
        QTemporaryDir profile;
        MenuShortcuts shortcuts(profile.path());
        QCOMPARE(shortcuts.label("file.new-folder"), QString("⌘N"));
        QCOMPARE(shortcuts.label("file.make-alias"), QString("⌘M"));
        QCOMPARE(shortcuts.label("file.move-to-trash"), QString("⌘⌫"));
        QCOMPARE(shortcuts.label("special.empty-trash"), QString("⇧⌘⌫"));
        QCOMPARE(shortcuts.label("view.view-options"), QString("⌘J"));
        QCOMPARE(shortcuts.label("help.mac-help"), QString("⌘?"));
        QCOMPARE(shortcuts.label("file.encrypt"), QString());
        QCOMPARE(shortcuts.label("no.such-command"), QString());
        QVERIFY(!QFile::exists(profile.filePath("menu-shortcuts.json")));
    }
    void theUsersKeyIsSavedAndShownEverywhere()
    {
        QTemporaryDir profile;
        MenuShortcuts desktop(profile.path());
        QVERIFY(desktop.set("file.new-folder", "Meta+Shift+N"));
        QCOMPARE(desktop.label("file.new-folder"), QString("⇧⌘N"));
        // A Finder window started afterwards reads the same file.
        MenuShortcuts finder(profile.path());
        QCOMPARE(finder.label("file.new-folder"), QString("⇧⌘N"));
        // And one already running hears about later changes.
        QSignalSpy changed(&finder, &MenuShortcuts::changed);
        QVERIFY(desktop.set("file.make-alias", "Meta+Alt+M"));
        QTRY_VERIFY(changed.count() > 0);
        QCOMPARE(finder.label("file.make-alias"), QString("⌥⌘M"));
        // Back to 9.2.2's: nothing custom is kept.
        desktop.reset("file.new-folder");
        QCOMPARE(desktop.label("file.new-folder"), QString("⌘N"));
        desktop.resetAll();
        QCOMPARE(desktop.label("file.make-alias"), QString("⌘M"));
        const auto commands = desktop.commands();
        QVERIFY(std::none_of(commands.cbegin(), commands.cend(),
                             [](const QVariant &c) { return c.toMap().value("custom").toBool(); }));
    }
    void aCommandCanHaveNoKey()
    {
        QTemporaryDir profile;
        MenuShortcuts shortcuts(profile.path());
        QVERIFY(shortcuts.set("file.duplicate", ""));
        QCOMPARE(shortcuts.label("file.duplicate"), QString());
        // Its old key is free for another command now.
        QVERIFY(shortcuts.set("file.make-alias", "Meta+D"));
        QCOMPARE(MenuShortcuts(profile.path()).label("file.duplicate"), QString());
    }
    void conflictsAndPlainKeysAreRefused()
    {
        QTemporaryDir profile;
        MenuShortcuts shortcuts(profile.path());
        QCOMPARE(shortcuts.conflict("file.make-alias", "Meta+N"), QString("File ▸ New Folder"));
        QVERIFY(!shortcuts.set("file.make-alias", "Meta+N"));
        QCOMPARE(shortcuts.conflict("file.make-alias", "Meta+Tab"), QString("switching applications"));
        QVERIFY(!shortcuts.set("file.make-alias", "Meta+Tab"));
        QVERIFY(!shortcuts.set("file.make-alias", "M")); // typing a name must not run a command
        QVERIFY(shortcuts.set("file.make-alias", "F6"));
        QCOMPARE(shortcuts.conflict("file.make-alias", "Meta+M"), QString()); // its own old key
        QCOMPARE(shortcuts.label("file.make-alias"), QString("F6"));
    }
    void aDamagedFileFallsBackToTheDefaults()
    {
        QTemporaryDir profile;
        QFile file(profile.filePath("menu-shortcuts.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"version":1,"shortcuts":{"file.open":"O","file.print":"Meta+Shift+P","bogus":"Meta+K",)"
                   R"("file.duplicate":"Meta+Alt+D"}})");
        file.close();
        MenuShortcuts shortcuts(profile.path());
        QCOMPARE(shortcuts.label("file.open"), QString("⌘O"));      // a plain letter is ignored
        QCOMPARE(shortcuts.label("file.duplicate"), QString("⌥⌘D")); // a good entry is kept
        QCOMPARE(shortcuts.sequence("bogus"), QString());
    }
    void recordedKeysReadAsMenusWriteThem()
    {
        QCOMPARE(MenuShortcuts::fromKeyEvent(Qt::Key_N, Qt::MetaModifier | Qt::ShiftModifier), QString("Meta+Shift+N"));
        QCOMPARE(MenuShortcuts::fromKeyEvent(Qt::Key_Question, Qt::MetaModifier | Qt::ShiftModifier), QString("Meta+?"));
        QCOMPARE(MenuShortcuts::fromKeyEvent(Qt::Key_Shift, Qt::ShiftModifier), QString());
        QCOMPARE(MenuShortcuts::glyphs("Ctrl+Alt+Meta+Shift+Left"), QString("⌃⌥⇧⌘←"));
    }
    void finderActionsFollowTheTable()
    {
        QTemporaryDir profile;
        MenuShortcuts shortcuts(profile.path());
        QAction open;
        open.setProperty("platinumExtraShortcuts", QVariant::fromValue(QList<QKeySequence>{QKeySequence(Qt::Key_Return)}));
        shortcuts.bind(&open, "file.open");
        QCOMPARE(open.shortcuts(), (QList<QKeySequence>{QKeySequence("Meta+O"), QKeySequence("Ctrl+O"),
                                                         QKeySequence(Qt::Key_Return)}));
        QVERIFY(shortcuts.set("file.open", "Meta+Shift+O"));
        QCOMPARE(open.shortcuts().first(), QKeySequence("Meta+Shift+O"));
    }
};

QTEST_MAIN(MenuShortcutsTests)
#include "menu_shortcuts_tests.moc"
