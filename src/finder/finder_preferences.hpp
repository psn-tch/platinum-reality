#pragma once
#include <QFileSystemWatcher>
#include <QObject>
#include <QSize>
#include <QStringList>
#include <QVariantMap>

// Edit ▸ Preferences…, the 9.2.2 Finder's (Lily Hewitt's VM, 2026-12-31), for the desktop and every Finder
// window at once: General (Simple Finder, spring-loaded folders and their delay, grid spacing), Views (the
// Standard views, which windows use until given their own), Labels (the seven labels' names); and Help ▸
// Show Balloons. Kept in the profile's finder-preferences.json; the desktop and Finder windows watch it.
class FinderPreferences final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    // Only the essential features and commands: shorter menus, no command keys.
    Q_PROPERTY(bool simpleFinder READ simpleFinder WRITE setSimpleFinder NOTIFY changed)
    Q_PROPERTY(bool springLoaded READ springLoaded WRITE setSpringLoaded NOTIFY changed)
    // The slider's five stops, Short (0) to Long (4); springDelayMs is the wait itself.
    Q_PROPERTY(int springDelay READ springDelay WRITE setSpringDelay NOTIFY changed)
    Q_PROPERTY(int springDelayMs READ springDelayMs NOTIFY changed)
    // "tight" (more items) or "wide" (neater arrangement).
    Q_PROPERTY(QString gridSpacing READ gridSpacing WRITE setGridSpacing NOTIFY changed)
    Q_PROPERTY(bool balloons READ balloons WRITE setBalloons NOTIFY changed)
    // Labels 1 to 7: 9.2.2's names (Essential, Hot…) until the user renames them.
    Q_PROPERTY(QStringList labelNames READ labelNames WRITE setLabelNames NOTIFY changed)
    // The desktop's View Options: its own once changed there, else the Standard icon view's; with
    // standard: true while it follows the Standard view.
    Q_PROPERTY(QVariantMap desktopView READ desktopView NOTIFY changed)
    // View ▸ as Buttons with the desktop in front: its icons on buttons that open with one click.
    Q_PROPERTY(bool desktopButtons READ desktopButtons WRITE setDesktopButtons NOTIFY changed)
  public:
    explicit FinderPreferences(QString profile, QObject *parent = nullptr);
    int revision() const { return m_revision; }
    bool simpleFinder() const { return m_simpleFinder; }
    bool springLoaded() const { return m_springLoaded; }
    int springDelay() const { return m_springDelay; }
    int springDelayMs() const;
    QString gridSpacing() const { return m_gridSpacing; }
    bool balloons() const { return m_balloons; }
    QStringList labelNames() const { return m_labelNames; }
    void setSimpleFinder(bool on);
    void setSpringLoaded(bool on);
    void setSpringDelay(int stop);
    void setGridSpacing(const QString &spacing);
    void setBalloons(bool on);
    void setLabelNames(const QStringList &names);
    Q_INVOKABLE void setLabelName(int label, const QString &name);
    Q_INVOKABLE static QStringList defaultLabelNames();
    // A Standard view ("icon", "button" or "list") as View Options shows it:
    //   icon, button: {arrangement: none|grid|keep, keepBy: name|modified|created|size|kind|label, size: small|large}
    //   list: {relativeDate, folderSizes, iconSize: small|medium|large,
    //          columns: {modified, created, size, kind, label, comments, version}}
    Q_INVOKABLE QVariantMap standardView(const QString &kind) const;
    Q_INVOKABLE void setStandardView(const QString &kind, const QVariantMap &options);
    QVariantMap desktopView() const;
    bool desktopButtons() const { return m_desktopButtons; }
    void setDesktopButtons(bool on);
    Q_INVOKABLE void setDesktopView(const QVariantMap &options);
    // View Options ▸ Set to Standard Views.
    Q_INVOKABLE void setDesktopStandard();
    // Any view's options made whole and valid: unknown keys dropped, missing ones as 9.2.2's defaults.
    Q_INVOKABLE static QVariantMap checkedView(const QString &kind, const QVariantMap &options);
    // Grid cells for icon views (pixels), from gridSpacing.
    Q_INVOKABLE QSize iconGrid(bool smallIcons) const;
    // Balloon Help's words for a menu command's id or a thing (balloon_help.hpp): {title, text}.
    Q_INVOKABLE QVariantMap balloonText(const QString &what) const;

  signals:
    void changed();
    void errorOccurred(QString message);

  private:
    void load();
    void save();
    QString m_profile;
    QFileSystemWatcher m_watcher;
    bool m_simpleFinder = false, m_springLoaded = true, m_balloons = false, m_desktopButtons = false;
    int m_springDelay = 4;
    QString m_gridSpacing = "wide";
    QStringList m_labelNames;
    QVariantMap m_standard, m_desktop;
    int m_revision = 0;
};
