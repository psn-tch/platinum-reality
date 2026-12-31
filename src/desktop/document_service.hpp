#pragma once
#include <QDBusContext>
#include <QObject>
class NativeManager;
// A narrow private-bus bridge for our own Finder; no arbitrary command API.
class DesktopDocumentService final : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.frankenstein.Desktop")
  public:
    explicit DesktopDocumentService(NativeManager *);
    ~DesktopDocumentService() override;
  public slots:
    bool OpenDocument(QString path, bool chooseApplication);
    bool DropFiles(QStringList paths, QString token);
    // The Finder's Special menu: "log-out", "sleep", "restart" or "shut-down", performed as the
    // desktop's own Special menu does; and whether the last three are offered.
    bool EndSession(QString command);
    bool PowerAvailable();
    // View ▸ as Window / as Pop-up Window for one of the calling Finder's own windows.
    bool SetPopUpWindow(uint surfaceId, bool popUp);
    bool IsPopUpWindow(uint surfaceId);
    // The Finder's File ▸ Find… (Command-F): Sherlock, as in 9.2.2.
    bool OpenSherlock();
    // The Finder's commands the desktop performs: "search-internet", "page-setup" or "help".
    bool FinderCommand(QString command);
    // File ▸ Print (readable documents in the workspace) and Print Window… (a Finder list as JSON rows).
    bool PrintFiles(QStringList paths);
    bool PrintListing(QString title, QString summary, QString rows);

  private:
    uint ownedPeerPid(const QString &binary) const;
    NativeManager *m_manager;
    bool m_registered = false;
};
