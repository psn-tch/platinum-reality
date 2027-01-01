#pragma once
#include <QMenu>
#include "file_operations.hpp"
#include <QFileSystemModel>
#include <QListView>
#include <QMap>
#include <QPointer>
#include <QMainWindow>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QTreeView>
#include <QPersistentModelIndex>
#include <functional>

// Spring-loaded folders (Mac OS 9): a drag held over a folder for a second opens it, so the
// drop can go further in. Moving off the folder, leaving the window or dropping cancels it.
class SpringLoading
{
  public:
    explicit SpringLoading(QAbstractItemView *view);
    void hover(QPoint at);
    void cancel();
    std::function<void(QString)> opened;
    // Preferences ▸ Spring-loaded folders, for every Finder window in this process.
    static inline bool enabled = true;
    static inline int delay = 1000;

  private:
    QAbstractItemView *m_view;
    QTimer m_timer;
    QPersistentModelIndex m_target;
};
class FolderIcons : public QListView
{
    Q_OBJECT
  public:
    explicit FolderIcons(QWidget *parent = nullptr);
    void restorePosition(const QModelIndex &index, QPoint point)
    {
        setPositionForIndex(point, index);
    }
  signals:
    void filesDropped(QStringList sources, QString destination, bool copy);
    void placementChanged();
    void springOpen(QString folder);

  protected:
    void startDrag(Qt::DropActions actions) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

  private:
    SpringLoading m_spring{this};
};
class FolderList final : public QTreeView
{
    Q_OBJECT
  public:
    explicit FolderList(QWidget *parent = nullptr);
  signals:
    void filesDropped(QStringList sources, QString destination, bool copy);
    void springOpen(QString folder);

  protected:
    void drawBranches(QPainter *, const QRect &, const QModelIndex &) const override;
    void startDrag(Qt::DropActions) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;

  private:
    SpringLoading m_spring{this};
};
class FinderWindow final : public QMainWindow
{
    Q_OBJECT
  public:
    FinderWindow(QString root, QString profile, QString directory, QWidget *parent = nullptr);
    QString directory() const
    {
        return m_directory;
    }
    void setViewMode(bool list);
    // View ▸ as Icons, as Buttons, as List: "icon", "button" or "list".
    void setView(const QString &kind);
    QString view() const
    {
        return m_viewKind;
    }
    // View Options: this window's own for a kind once changed there, else the Standard view's (Preferences).
    QVariantMap viewOptions(const QString &kind) const;
    bool customViews() const;
    void setViewOptions(const QString &kind, const QVariantMap &options);
    // View Options ▸ Set to Standard Views.
    void setStandardViews();
    // Names starting with a dot: shown in every Finder window or in none (View > Show Hidden
    // Files), and remembered in the profile's finder.ini.
    void setShowHidden(bool show);
    QVariantMap directoryState() const;
    QString dropDirectoryAt(QPoint windowPosition) const;
    static bool finishFileDrag(const QString &token);
    // File > Find…: names containing the text, in this folder and below (bounded, background).
    void findItems(const QString &text);
    // Special ▸ Sleep, Restart and Shut Down appear only when the desktop session offers them.
    void setPowerAvailable(bool available);
    void askDesktopPopUp(const QString &method, bool popUp);
    // Shows another folder in this window, as Dolphin does (Back returns). record: add to history.
    bool navigate(const QString &path, bool record = true);

  signals:
    void openFolder(QString path);
    // This window now shows another folder.
    void navigated(QString from, QString to);
    void openDocument(QString path, bool chooseApplication);
    void windowMenuRequested(QMenu *menu);
    // Special ▸ Log Out, Sleep, Restart or Shut Down: "log-out", "sleep", "restart", "shut-down".
    void sessionRequested(QString command);

  protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    QStringList selectedPaths() const;
    QStringList selectedNames() const;
    void openIndex(const QModelIndex &index);
    // With bytes, a copy: a determinate dialog ("1.2 GB of 4.5 GB") whose Stop sets cancel.
    void perform(QString label, std::function<FileResult()> job, std::shared_ptr<CopyProgress> bytes = {},
                 std::shared_ptr<std::atomic_bool> cancel = {});
    void saveState();
    void restorePositions();
    void updateActions();
    void showContextMenu(QAbstractItemView *view, QPoint position);
    // Paste the clipboard's files (copied or cut here, in another Finder or another file manager).
    void pasteInto(const QString &destination);
    std::function<void(QStringList, QString, bool)> m_receiveFiles;
    void showInfo(const QString &path);
    // Label ▸ for the selected items (0: None).
    void setLabel(int label);
    void updateTitle();
    void updateHeader();
    void updatePlaces();
    QStringList m_back, m_forward;
    class QLabel *m_header = nullptr;
    class QLineEdit *m_path = nullptr;
    class QListWidget *m_places = nullptr;
    class QToolButton *m_backButton = nullptr, *m_forwardButton = nullptr, *m_upButton = nullptr;
    QString m_root, m_profile, m_directory, m_stateKey;
    // The menu commands' keys (MenuShortcuts, shared with the desktop: Keyboard ▸ Menu Shortcuts…).
    class MenuShortcuts *m_shortcuts = nullptr;
    // Asks the desktop (DesktopDocumentService) to do one of the Finder's commands it performs.
    void askDesktop(const QString &method, const QVariantList &arguments);
    FileOperations m_operations;
    QFileSystemModel *m_model;
    FolderIcons *m_icons;
    FolderList *m_list;
    QStackedWidget *m_views;
    std::unique_ptr<QSettings> m_settings;
    bool m_busy = false;
    bool m_directoryReady = false;
    // Open Get Info windows by item path: asking again brings the same window forward.
    QMap<QString, QPointer<QWidget>> m_infoWindows;
    QList<QAction *> m_powerActions;
    // Edit ▸ Preferences…, shared with the desktop and every Finder window (finder-preferences.json).
    class FinderPreferences *m_preferences = nullptr;
    QString m_viewKind = "icon";
    bool m_powerAvailable = false;
    // The menus' commands in 9.2.2's order ("-" a line), and Simple Finder's shorter ones.
    QList<std::tuple<QMenu *, QStringList, QStringList>> m_menuOrders;
    QHash<QMenu *, QList<QAction *>> m_menuActions;
    void applyView();
    void applyPreferences();
    void layOutMenus();
    // View ▸ Arrange (icons and buttons) or Sort List (a list), by name, date, size, kind or label.
    void arrangeBy(const QString &order);
    void showViewOptions();
    // Help ▸ Show Balloons over this window's items and menus.
    bool eventFilter(QObject *watched, QEvent *event) override;
    void itemBalloon(QAbstractItemView *view, QPoint at);
    QHash<QString, QString> m_balloonIds;
};
