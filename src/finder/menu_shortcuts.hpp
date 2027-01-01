#pragma once
#include <QFileSystemWatcher>
#include <QHash>
#include <QKeySequence>
#include <QObject>
#include <QVariantList>

class QAction;

// The menu commands' keyboard shortcuts, the desktop's and the Finder's, in one table: 9.2.2's
// keys by default (New Folder Command-N, Make Alias Command-M...), any the user changed in
// Keyboard ▸ Menu Shortcuts… kept in the profile's menu-shortcuts.json (Lily Hewitt, 2026-12-31:
// "if someone changes a shortcut it will use theirs"). Menus show the key from here and the same
// key runs the command, in the desktop and in Finder windows, which watch the file.
// Sequences are Qt's portable text with Meta as Command ("Meta+Shift+Backspace").
class MenuShortcuts final : public QObject
{
    Q_OBJECT
    // Bumped on every change, for bindings that read label().
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    // [{id, menu, title, sequence, label, defaultLabel, custom}], in menu order.
    Q_PROPERTY(QVariantList commands READ commands NOTIFY changed)
  public:
    explicit MenuShortcuts(QString profile, QObject *parent = nullptr);
    int revision() const { return m_revision; }
    QVariantList commands() const;
    // The command's sequence ("" when it has none, or for an unknown id).
    Q_INVOKABLE QString sequence(const QString &id) const;
    // As the menu shows it: "⇧⌘⌫".
    Q_INVOKABLE QString label(const QString &id) const;
    // Sets the command's key; "" leaves it without one. False for an unknown id, a key no menu
    // could take (a plain letter), or one another command has (conflict() names it).
    Q_INVOKABLE bool set(const QString &id, const QString &sequence);
    Q_INVOKABLE QString conflict(const QString &id, const QString &sequence) const;
    Q_INVOKABLE void reset(const QString &id);
    Q_INVOKABLE void resetAll();
    // "⌘N" for "Meta+N": Control, Option, Shift, Command, then the key, as Mac OS menus write them.
    Q_INVOKABLE static QString glyphs(const QString &sequence);
    // A recorded key press as a sequence ("" for a modifier alone).
    Q_INVOKABLE static QString fromKeyEvent(int key, int modifiers);
    static bool acceptable(const QString &sequence);
    // For a Finder window's QAction: the command's key as Command, with Control as an
    // alternative (setClassicShortcuts' rule), updated whenever the table changes.
    void bind(QAction *action, const QString &id);
    // Preferences ▸ Simple Finder: the bound actions keep no command keys (their extra keys stay).
    void setSuspended(bool suspended);

  signals:
    void changed();
    void errorOccurred(QString message);

  private:
    void load();
    bool save(const QHash<QString, QString> &custom);
    void apply(QAction *action, const QString &id) const;
    QString m_profile;
    QHash<QString, QString> m_custom;
    QFileSystemWatcher m_watcher;
    QList<QPair<QAction *, QString>> m_bound;
    int m_revision = 0;
    bool m_suspended = false;
};
