#pragma once
#include "energy_settings.hpp"
#include "print_service.hpp"
#include "finder/menu_shortcuts.hpp"
#include "finder/finder_preferences.hpp"
#include "sticky_notes.hpp"
#include "input_settings.hpp"
#include "interface_sounds.hpp"
#include "battery_status.hpp"
#include "policy/transition.hpp"
#include "window_presentation.hpp"
#include "display_layout.hpp"
#include "display_topology_feed.hpp"
#include "power_control.hpp"
#include "removable_media.hpp"
#include "fingerprints.hpp"
#include "camera_switch.hpp"
#include "startup_disk.hpp"
#include "erase_disk.hpp"
#include "speech.hpp"
#include "locations.hpp"
#include "system_sounds.hpp"
#include "startup_items.hpp"
#include "locale_settings.hpp"
#include "memory_info.hpp"
#include "file_search.hpp"
#include "system_profile.hpp"
#include "handheld.hpp"
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QAbstractListModel>
#include <QPointer>
#include <QProcess>
#include <QQuickView>
#include <QSet>
#include <memory>
#include <QWaylandQuickCompositor>
#include <QWaylandXdgShell>
class MenuBroker;
class DesktopItems;
class NotePad;
class Scrapbook;
class KeyCaps;
class ApplicationCatalog;
class AppearanceSettings;
class QWaylandSurface;
class QWaylandClient;
class X11Bridge;
class ApplicationAttention;
class WalletActivation;
class PointerConstraints;
class NotificationServer;
class StatusItems;
class SessionControl;
class IdleInhibition;
struct WindowMoveSnapshot;
struct wl_protocol_logger;

class ManagedWindow final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(qulonglong id READ id CONSTANT)
    Q_PROPERTY(int x READ x NOTIFY changed)
    Q_PROPERTY(int y READ y NOTIFY changed)
    Q_PROPERTY(int width READ width NOTIFY changed)
    Q_PROPERTY(int height READ height NOTIFY changed)
    Q_PROPERTY(int layer READ layer NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(bool shown READ shown NOTIFY changed)
    Q_PROPERTY(bool collapsed READ collapsed NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(bool canShade READ canShade NOTIFY changed)
    Q_PROPERTY(bool modal READ modal NOTIFY changed)
    Q_PROPERTY(bool canResize READ canResize NOTIFY changed)
    Q_PROPERTY(bool canZoom READ canZoom NOTIFY changed)
    Q_PROPERTY(bool hasCloseBox READ hasCloseBox NOTIFY changed)
    Q_PROPERTY(bool serverDecorated READ serverDecorated NOTIFY changed)
    // Where a self-decorated window's visible edge lies in its surface (the shadow it draws
    // around itself): the desktop places that edge, not the shadow, at the window position.
    Q_PROPERTY(QPoint contentOffset READ contentOffset NOTIFY changed)
    Q_PROPERTY(bool fullScreen READ isFullScreen NOTIFY changed)
    Q_PROPERTY(QRect fullScreenRect READ fullScreenRect NOTIFY changed)
    Q_PROPERTY(QObject *shell READ shell CONSTANT)
    // Pop-up windows (Mac OS 9 Finder, View ▸ as Pop-up Window): a folder window that lives
    // as a tab at the bottom of its screen and opens upward from it. popUpScreen is that screen.
    Q_PROPERTY(bool canPopUp READ canPopUp NOTIFY changed)
    Q_PROPERTY(bool popUp READ isPopUp NOTIFY changed)
    Q_PROPERTY(bool popUpOpen READ isPopUpOpen NOTIFY changed)
    Q_PROPERTY(int popUpTabX READ popUpTabX NOTIFY changed)
    Q_PROPERTY(QRect popUpScreen READ popUpScreen NOTIFY changed)
  public:
    explicit ManagedWindow(QObject *parent = nullptr) : QObject(parent) {}
    qulonglong id() const
    {
        return identity.value;
    }
    int x() const
    {
        return geometry.position.x;
    }
    int y() const
    {
        return geometry.position.y;
    }
    int width() const
    {
        return int(geometry.observed_size.width);
    }
    int height() const
    {
        return int(geometry.observed_size.height);
    }
    int layer() const
    {
        return z;
    }
    QString title() const
    {
        return top ? top->title() : QString();
    }
    bool shown() const
    {
        return visible;
    }
    bool collapsed() const
    {
        return shaded;
    }
    bool active() const
    {
        return selected;
    }
    bool canShade() const
    {
        return shadeAllowed;
    }
    bool modal() const;
    bool canResize() const
    {
        return top && windowPresentation(modal(), top->minSize(), top->maxSize()).resize;
    }
    bool canZoom() const
    {
        return top && windowPresentation(modal(), top->minSize(), top->maxSize()).zoom;
    }
    bool serverDecorated() const
    {
        return top && (classicBrowserFrame ||
                       top->decorationMode() == QWaylandXdgToplevel::ServerSideDecoration);
    }
    QPoint contentOffset() const
    {
        return xdg && !serverDecorated() ? xdg->windowGeometry().topLeft() : QPoint();
    }
    bool isFullScreen() const
    {
        return fullScreen;
    }
    QRect fullScreenRect() const { return fullScreenGeometry; }
    bool hasCloseBox() const
    {
        return serverDecorated() && !modal();
    }
    QObject *shell() const
    {
        return xdg;
    }
    // Only the Finder's own folder windows, as in 9.2.2.
    bool canPopUp() const
    {
        return top && serverDecorated() && !modal() && !fullScreen && !viaX11Bridge &&
               top->appId() == QLatin1String("org.frankenstein.Finder");
    }
    bool isPopUp() const { return popUpWindow; }
    bool isPopUpOpen() const { return popUpWindow && popUpShown; }
    int popUpTabX() const { return tabX; }
    QRect popUpScreen() const { return popUpArea; }
    frankenstein::policy::WindowId identity;
    frankenstein::policy::ContentGeometry geometry;
    QPointer<QWaylandXdgToplevel> top;
    QPointer<QWaylandXdgSurface> xdg;
    QWaylandClient *clientIdentity = nullptr; // comparison only, never dereferenced
    bool viaX11Bridge = false;
    bool visible = true, shaded = false, selected = false, shadeAllowed = false;
    bool classicBrowserFrame = false;
    // A password box: a window of the session's polkit agent (startAuthenticationAgent).
    bool authentication = false;
    int z = 0;
    QSize userSize;
    struct DisconnectedPlacement
    {
        DisplayOutput output;
        QPoint offset;
        QSize size;
    };
    std::optional<DisconnectedPlacement> disconnectedPlacement;
    // Where zoom moved the window from, to fit it on the zoom box's screen; empty if it did not move.
    std::optional<QPoint> userPosition;
    bool zoomed = false;
    // Right-click on the title bar: the whole screen (below the menu bar), and back to filledRestore.
    bool filled = false, fillPending = false;
    QRect filledRestore;
    // Where the fill put the window; a filled window dragged away from it fills again where it is.
    QPoint filledAt;
    // Where the click that asked to fill was, for a fill that waits for the shade to roll down.
    std::optional<QPointF> fillPointer;
    // A client-requested full screen: it covers the desktop without chrome and
    // returns to restoreSize when the client leaves full screen.
    bool fullScreen = false;
    QRect fullScreenGeometry;
    bool restoreNeedsRescue = false;
    QSize restoreSize;
    bool configuredActive = false;
    bool popUpWindow = false, popUpShown = false;
    int tabX = 0;
    QRect popUpArea;
    bool shadeInMotion = false;
  signals:
    void changed();
};

class NativeManager final : public QAbstractListModel
{
    Q_OBJECT
    friend class DesktopTests; // Exercise monitor policy without a Wayland socket.
    Q_PROPERTY(QString activeApplication READ activeApplication NOTIFY contextChanged)
    Q_PROPERTY(int menuBarHeight READ menuBarHeight NOTIFY menuBarHeightChanged)
    Q_PROPERTY(bool canCloseActiveWindow READ canCloseActiveWindow NOTIFY contextChanged)
    Q_PROPERTY(qulonglong activeWindowId READ activeWindowId NOTIFY contextChanged)
    Q_PROPERTY(bool shellMenuKeyboardMode MEMBER m_shellMenuKeyboardMode)
    Q_PROPERTY(QVariantList applications READ applications NOTIFY contextChanged)
    // Workspaces, as in Sway/i3 (Lily Hewitt, 2026-11-12): the one showing on the current screen.
    Q_PROPERTY(int shownWorkspace READ shownWorkspace NOTIFY contextChanged)
    Q_PROPERTY(bool restartDesktopAvailable READ restartDesktopAvailable CONSTANT)
    Q_PROPERTY(bool gameModeAvailable READ gameModeAvailable CONSTANT)
    // Each screen's connector name and the workspace it shows, for the desktop's own windows.
    Q_PROPERTY(QVariantMap screenWorkspaces READ screenWorkspaces NOTIFY contextChanged)
    Q_PROPERTY(QString workspace READ workspace CONSTANT)
    Q_PROPERTY(bool menuOpen READ menuOpen NOTIFY contextChanged)
    Q_PROPERTY(QObject *menuBroker READ menuBroker CONSTANT)
    Q_PROPERTY(qreal hostScale READ hostScale NOTIFY hostScaleChanged)
    Q_PROPERTY(QRect primaryDisplayRect READ primaryDisplayRect NOTIFY displayLayoutChanged)
    // Monitors control panel: {name, x, y, width, height, scale, transform, primary, internal}.
    Q_PROPERTY(QVariantList displayOutputs READ displayOutputs NOTIFY displayLayoutChanged)
    Q_PROPERTY(bool mirroredDisplays READ mirroredDisplays NOTIFY displayLayoutChanged)
    // A published topology (the extended display session) and the supervisor's control socket.
    Q_PROPERTY(bool displayArrangementAvailable READ displayArrangementAvailable NOTIFY displayLayoutChanged)
    Q_PROPERTY(bool displayRequestBusy READ displayRequestBusy NOTIFY displayRequestChanged)
    // Monitors control panel: every connected display shows the desktop, from the next login.
    // The session supervisor reads <profile>/displays.json; off by default.
    Q_PROPERTY(bool useAllDisplays READ useAllDisplays NOTIFY useAllDisplaysChanged)
    // A managed display session (every real login): each connected display can be turned on or
    // off at once. displaysOff lists the connected ones that are off ({name, label, lidClosed}).
    Q_PROPERTY(bool displaySwitchingAvailable READ displaySwitchingAvailable NOTIFY displayLayoutChanged)
    Q_PROPERTY(QVariantList displaysOff READ displaysOff NOTIFY displayLayoutChanged)
    // A switched display waits for "Keep"; the supervisor reverts it after 15 seconds otherwise.
    Q_PROPERTY(bool displayChangePending READ displayChangePending NOTIFY displayLayoutChanged)
    // Mirror displays: the displays ({name, label}) that show the main display.
    Q_PROPERTY(QVariantList displayMirrors READ displayMirrors NOTIFY displayLayoutChanged)
    Q_PROPERTY(QObject *desktopItems READ desktopItems CONSTANT)
    Q_PROPERTY(bool desktopActive READ desktopActive NOTIFY contextChanged)
    // A password box that is up (polkit asked for a password): the layer of its frontmost window
    // and its application's id, or 0. A desktop-owned window that asked waits beneath it.
    Q_PROPERTY(int authenticationLayer READ authenticationLayer NOTIFY contextChanged)
    Q_PROPERTY(qulonglong authenticationApplication READ authenticationApplication NOTIFY contextChanged)
    Q_PROPERTY(bool shellModal READ shellModal NOTIFY contextChanged)
    Q_PROPERTY(QObject *applicationCatalog READ applicationCatalog CONSTANT)
    Q_PROPERTY(QObject *appearance READ appearance CONSTANT)
    // The Keyboard and Mouse & Trackpad panels' choices (InputSettings).
    Q_PROPERTY(QObject *input READ input CONSTANT)
    // The Energy Saver panel's choices (EnergySettings).
    Q_PROPERTY(QObject *energy READ energy CONSTANT)
    // The menu commands' keys, 9.2.2's or the user's (MenuShortcuts; Keyboard ▸ Menu Shortcuts…).
    Q_PROPERTY(QObject *menuShortcuts READ menuShortcuts CONSTANT)
    // Edit ▸ Preferences… and Help ▸ Show Balloons, shared with Finder windows (finder-preferences.json).
    Q_PROPERTY(QObject *finderPreferences READ finderPreferences CONSTANT)
    // File ▸ Print, Page Setup… and Print Desktop… (PrintService, to the Printer Selector's printer).
    Q_PROPERTY(QObject *printing READ printing CONSTANT)
    // Sticky Notes on the desktop (StickyNotes).
    Q_PROPERTY(QObject *stickies READ stickies CONSTANT)
    // Note Pad's eight pages (NotePad).
    Q_PROPERTY(QObject *notePad READ notePad CONSTANT)
    // The Scrapbook's kept clipboard items (Scrapbook).
    Q_PROPERTY(QObject *scrapbook READ scrapbook CONSTANT)
    // Key Caps' labels for the applications' keyboard layout (KeyCaps).
    Q_PROPERTY(QObject *keyCaps READ keyCaps CONSTANT)
    Q_PROPERTY(QObject *screenshots READ screenshots CONSTANT)
    Q_PROPERTY(QObject *systemControls READ systemControls CONSTANT)
    Q_PROPERTY(QObject *assetImporter READ assetImporter CONSTANT)
    Q_PROPERTY(QObject *softwareUpdate READ softwareUpdate CONSTANT)
    Q_PROPERTY(QObject *printers READ printers CONSTANT)
    Q_PROPERTY(QObject *keychains READ keychains CONSTANT)
    Q_PROPERTY(QObject *audio READ audio CONSTANT)
    // BlueZ on the host's system bus (docs/bluetooth.md); unavailable without a compositor.
    Q_PROPERTY(QObject *bluetooth READ bluetooth CONSTANT)
    // Wi-Fi networks through iwd on the host's system bus (docs/wifi.md); as Bluetooth.
    Q_PROPERTY(QObject *wifi READ wifi CONSTANT)
    Q_PROPERTY(QObject *removableMedia READ removableMedia CONSTANT)
    Q_PROPERTY(QObject *handheld READ handheld CONSTANT)
    // fprintd and fingerprint login (docs/fingerprints.md); host fprintd only in a real session.
    Q_PROPERTY(QObject *fingerprints READ fingerprints CONSTANT)
    // The Control Strip's Camera switch (docs/camera-switch.md).
    Q_PROPERTY(QObject *camera READ camera CONSTANT)
    // Startup Disk (docs/startup-disk.md).
    Q_PROPERTY(QObject *startupDisk READ startupDisk CONSTANT)
    // Special ▸ Erase Disk… (docs/erase-disk.md).
    Q_PROPERTY(QObject *eraseDisk READ eraseDisk CONSTANT)
    // Speech and Talking Alerts (docs/speech.md).
    Q_PROPERTY(QObject *speech READ speech CONSTANT)
    // Location Manager (docs/location-manager.md).
    Q_PROPERTY(QObject *locations READ locations CONSTANT)
    // Sound ▸ Alert Sounds ▸ Mac sounds only (docs/alert-sounds.md).
    Q_PROPERTY(QObject *systemSounds READ systemSounds CONSTANT)
    // Extensions Manager: the programs that start at login (startup_items.hpp).
    Q_PROPERTY(QObject *startupItems READ startupItems CONSTANT)
    // Numbers and Text: the number format and text behavior for programs (locale.conf).
    Q_PROPERTY(QObject *localeSettings READ localeSettings CONSTANT)
    // Memory: the page cache, swap and the /tmp RAM disk, as they are.
    Q_PROPERTY(QObject *memoryInfo READ memoryInfo CONSTANT)
    // Sherlock's Files channel.
    Q_PROPERTY(QObject *fileSearch READ fileSearch CONSTANT)
    // Apple System Profiler's facts.
    Q_PROPERTY(QObject *systemProfile READ systemProfile CONSTANT)
    // Special ▸ Sleep, Restart and Shut Down: only in the whole session (power_control.hpp).
    Q_PROPERTY(bool powerAvailable READ powerAvailable CONSTANT)
    // Alert sounds (docs/alert-sounds.md); silent outside a real session.
    Q_PROPERTY(QObject *alertSounds READ alertSounds CONSTANT)
    Q_PROPERTY(QObject *interfaceSounds READ interfaceSounds CONSTANT)
    Q_PROPERTY(QObject *startupSound READ startupSound CONSTANT)
    Q_PROPERTY(QObject *battery READ battery CONSTANT)
    // The user's own assets (icons/, sounds/), e.g. imported from their Mac OS 9; never bundled.
    Q_PROPERTY(QString personalAssets READ personalAssets CONSTANT)
    // The Control Strip modules with their own icon there (icons/control-strip/<module>.png), read
    // again after an import, so the strip never asks for an icon that is not there.
    Q_PROPERTY(QStringList personalStripIcons READ personalStripIcons NOTIFY personalStripIconsChanged)
    // Likewise the control panels with their 9.2.2 icon (icons/control-panels/<panel id>.png).
    Q_PROPERTY(QStringList personalControlPanelIcons READ personalControlPanelIcons NOTIFY personalStripIconsChanged)
    Q_PROPERTY(QObject *clipboard READ clipboard CONSTANT)
    // One of the desktop's own menus is open (set by Desktop.qml): a key closes it.
    Q_PROPERTY(bool shellMenuOpen MEMBER m_shellMenuOpen)
    Q_PROPERTY(bool nativeDragging READ nativeDragging NOTIFY nativeDragChanged)
    Q_PROPERTY(bool windowMoveActive READ windowMoveActive NOTIFY windowMoveChanged)
    Q_PROPERTY(bool windowMovePreviewVisible READ windowMovePreviewVisible NOTIFY windowMoveChanged)
    Q_PROPERTY(QRect windowMoveRect READ windowMoveRect NOTIFY windowMoveChanged)
    Q_PROPERTY(qulonglong windowMoveGeneration READ windowMoveGeneration NOTIFY windowMoveChanged)
    Q_PROPERTY(QPoint nativeDragPosition READ nativeDragPosition NOTIFY nativeDragChanged)
    Q_PROPERTY(bool nativeDragCopy READ nativeDragCopy NOTIFY nativeDragChanged)
    Q_PROPERTY(bool nativeDragOnDesktop READ nativeDragOnDesktop NOTIFY nativeDragChanged)
    Q_PROPERTY(QObject *nativeDragIcon READ nativeDragIcon NOTIFY nativeDragChanged)
    Q_PROPERTY(qulonglong desktopDropWindow READ desktopDropWindow NOTIFY desktopDropTargetChanged)
    Q_PROPERTY(QVariantList recentApplications READ recentApplications NOTIFY recentApplicationsChanged)
    Q_PROPERTY(QVariantList recentDocuments READ recentDocuments NOTIFY recentDocumentsChanged)
    Q_PROPERTY(bool pointerCaptured READ pointerCaptured NOTIFY pointerCaptureChanged)
    // Session-bus services for applications; null without a compositor (shell previews, tests).
    Q_PROPERTY(QObject *notifications READ notifications CONSTANT)
    Q_PROPERTY(QObject *statusItems READ statusItems CONSTANT)
    // An application asked to keep the session awake (video, games).
    Q_PROPERTY(bool idleInhibited READ idleInhibited NOTIFY idleInhibitionChanged)
  public:
    NativeManager(QWaylandQuickCompositor *compositor, QQuickView *view, QString workspace,
                  QString profile, QString stateFile, QStringList applicationDirectories = {},
                  QObject *parent = nullptr);
    ~NativeManager() override;
    bool receiveDesktopDrop(uint receiverPid, QStringList paths, QString token);
    qulonglong desktopDropWindow() const
    {
        return m_desktopDropWindow;
    }
    Q_INVOKABLE void updateDesktopDragTarget(int x, int y);
    Q_INVOKABLE void finishDesktopDrag(int x, int y, bool copy);
    bool nativeDragging() const
    {
        return m_nativeDragging;
    }
    QPoint nativeDragPosition() const
    {
        return m_nativeDragPosition;
    }
    bool nativeDragCopy() const
    {
        return m_nativeDragCopy;
    }
    bool nativeDragOnDesktop() const
    {
        return m_nativeDragOnDesktop;
    }
    QObject *nativeDragIcon() const;
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    QString activeApplication() const;
    QVariantList applications() const;
    // App identity, not a translated display name. Empty means use the independent glyph.
    Q_INVOKABLE QUrl applicationIcon(QString identity, int size = 16) const;
    Q_INVOKABLE void refreshApplicationIcons();
    QString profileDirectory() const { return m_profile; }
    QString workspace() const
    {
        return m_workspace;
    }
    bool menuOpen() const
    {
        return bool(m_state.menu);
    }
    QObject *menuBroker() const;
    QObject *desktopItems() const;
    QObject *applicationCatalog() const;
    QObject *appearance() const;
    QObject *input() const;
    QObject *energy() const;
    QObject *menuShortcuts() const;
    QObject *finderPreferences() const { return m_finderPreferences; }
    QObject *stickies() const;
    QObject *notePad() const;
    QObject *scrapbook() const;
    QObject *keyCaps() const;
    QObject *screenshots() const;
    QObject *systemControls() const { return m_systemControls; }
    QObject *assetImporter() const { return m_assetImporter; }
    QObject *softwareUpdate() const { return m_softwareUpdate; }
    QObject *printers() const { return m_printers; }
    QObject *printing() const;
    QObject *keychains() const { return m_keychains; }
    QObject *audio() const { return m_audio; }
    QObject *bluetooth() const { return m_bluetooth; }
    QObject *wifi() const { return m_wifi; }
    QObject *removableMedia() const { return m_removableMedia; }
    QObject *handheld() const { return m_handheld; }
    QObject *fingerprints() const { return m_fingerprints; }
    QObject *camera() const { return m_camera; }
    QObject *startupDisk() const { return m_startupDisk; }
    QObject *eraseDisk() const { return m_eraseDisk; }
    QObject *speech() const { return m_speech; }
    QObject *locations() const { return m_locations; }
    QObject *systemSounds() const { return m_systemSounds; }
    QObject *startupItems() const { return m_startupItems; }
    QObject *localeSettings() const { return m_localeSettings; }
    QObject *memoryInfo() const { return m_memoryInfo; }
    QObject *fileSearch() const { return m_fileSearch; }
    QObject *systemProfile() const { return m_systemProfile; }
    // Favorites (the Apple menu's submenu; File ▸ Add To Favorites on the desktop and in the Finder).
    Q_INVOKABLE QVariantList favorites() const;
    Q_INVOKABLE int addFavorites(const QStringList &paths);
    Q_INVOKABLE QString favoritesFolder() const;
    // The Launcher (docs/launcher.md): the aliases in the Launcher Items folder, by name:
    // [{name, link, target, folder, exists, application}], application being the id of the
    // application an alias to a listed .desktop file opens. launcherItemsChanged follows the folder.
    Q_INVOKABLE QVariantList launcherItems();
    Q_INVOKABLE QString launcherFolder();
    // File ▸ Add To Launcher (files and folders) and the Applications window's Add To Launcher.
    Q_INVOKABLE int addToLauncher(const QStringList &paths);
    Q_INVOKABLE bool addApplicationToLauncher(const QString &id);
    // Opens what an alias in the Launcher is: its application, folder or document.
    Q_INVOKABLE void openLauncherItem(const QString &link);
    // Opens an item as the Finder would: an application (.desktop), a folder or a document; false when
    // it is gone (Location Manager's Auto-Open Items).
    Q_INVOKABLE bool openItem(const QString &path);
    // A folder's items for choosing one, as the Finder may show them (hidden ones left out), by name:
    // [{name, path, folder}]; at most 2,000. Empty for a folder the Finder can't open.
    Q_INVOKABLE QVariantList folderItems(const QString &path) const;
    // Where an item is, for showing it as 9.2.2 does ("Appearance on toot toot"): {name, disk, exists,
    // folders: [{name, path}] from the item (a folder) or its folder up to its disk's top, named as the
    // Finder names it}.
    Q_INVOKABLE QVariantMap itemPlace(const QString &path) const;
    // Once per login (not after Restart Desktop): starts the startup items that are On.
    void startStartupItems();
    // Once per Qt version: says when the running Qt differs from the one the desktop was built with.
    void noticeQtVersion();
    QObject *alertSounds() const { return m_alertSounds; }
    QObject *interfaceSounds() const { return m_interfaceSounds; }
    QObject *startupSound() const { return m_startupSound; }
    QObject *battery() const { return m_battery; }
    QString personalAssets() const { return m_personalAssets; }
    QStringList personalStripIcons() const;
    QStringList personalControlPanelIcons() const;
    // A file of the user's own assets ("icons/about-logo.png") as a URL, or empty when it is not there,
    // so an optional picture is never asked for (each missing one is a warning in the journal).
    Q_INVOKABLE QUrl personalAsset(const QString &name) const;
    QObject *clipboard() const { return m_clipboard; }
    bool readableDocument(const QString &path) const;
    Q_INVOKABLE void requestOpenDocument(QString path, bool chooseApplication = false);
    // File ▸ Search Internet…: the words searched for in the web browser (DuckDuckGo, which keeps
    // no search history). False without a browser.
    Q_INVOKABLE bool searchInternet(const QString &words);
    Q_INVOKABLE bool hasWebBrowser() const;
    Q_INVOKABLE void launchApplication(QString id, QString document = {}, bool remember = false);
    bool desktopActive() const
    {
        return m_state.active.desktop;
    }
    Q_INVOKABLE bool activateDesktop();
    Q_INVOKABLE bool activateDesktopAt(int x, int y);
    Q_INVOKABLE bool activateDesktopOn(const QString &output);
    Q_INVOKABLE QString focusedOutput() const;
    Q_INVOKABLE QString pointerOutput() const;
    Q_INVOKABLE QString outputAt(int x, int y) const;
    Q_INVOKABLE QVariantMap monitorContext(const QString &output) const;
    Q_INVOKABLE bool activateMonitorWindow(const QString &output, qulonglong id);
    Q_INVOKABLE void activateMonitorApplication(const QString &output, qulonglong id);
    Q_INVOKABLE void hideMonitorApplication(const QString &output, bool others);
    bool mirroredDisplays() const;
    bool shellModal() const
    {
        return !m_shellModals.isEmpty();
    }
    Q_INVOKABLE qulonglong beginShellModal();
    Q_INVOKABLE void endShellModal(qulonglong token);
    qreal hostScale() const
    {
        return m_view->devicePixelRatio();
    }
    void setMenuEndpoint(QWaylandSurface *, QString service, QString path);
    Q_INVOKABLE void activate(qulonglong id, bool expand = false);
    // The keyboard back to whatever is in front: the front application window, else the desktop
    // (after a desktop-owned window such as the Clipboard closes).
    Q_INVOKABLE void refocus();
    Q_INVOKABLE void contextClickWindow(qulonglong id, QPointF scenePoint);
    Q_INVOKABLE void activateApplication(qulonglong id);
    Q_INVOKABLE void shade(qulonglong id);
    // Pop-up windows. setPopUp: View ▸ as Pop-up Window / as Window. A pop-up is open exactly
    // while it is the active window: togglePopUp activates it or hands activation to the desktop.
    Q_INVOKABLE bool setPopUp(qulonglong id, bool popUp);
    Q_INVOKABLE void togglePopUp(qulonglong id);
    // A title bar released at the very bottom of its screen makes a Finder window a pop-up there.
    Q_INVOKABLE bool dropAtScreenBottom(qulonglong id, QPointF pointer);
    // The tab dragged along the bottom (its new left edge), or up and away: a regular window
    // again, its frame's top left where the tab was dropped.
    Q_INVOKABLE void movePopUpTab(qulonglong id, int x);
    Q_INVOKABLE void releasePopUp(qulonglong id, int x, int y);
    // The corner grips: a new left edge and content size, still standing on the screen's bottom.
    Q_INVOKABLE void resizePopUp(qulonglong id, int x, int width, int height);
    // For the Finder over D-Bus: request 1 or 0 sets, -1 asks. Only that client's own surface.
    bool popUpForSurface(uint pid, uint surfaceId, int request);
    Q_INVOKABLE void setShadeInMotion(qulonglong id, bool running);
    Q_INVOKABLE void moveWindow(qulonglong id, int x, int y);
    Q_INVOKABLE void beginWindowMove(qulonglong id, QPointF pointer);
    Q_INVOKABLE void finishWindowMove(qulonglong id, bool commit = true);
    Q_INVOKABLE void beginShellWindowMove(QQuickItem *item, QPointF pointer);
    Q_INVOKABLE void finishShellWindowMove(QQuickItem *item, bool commit = true);
    Q_INVOKABLE void clientMovePosition(qulonglong id, int x, int y);
    bool windowMoveActive() const { return m_state.move.has_value() || m_shellMoveItem; }
    bool windowMovePreviewVisible() const { return m_movePreviewVisible; }
    QRect windowMoveRect() const;
    qulonglong windowMoveGeneration() const;
    Q_INVOKABLE void resizeWindow(qulonglong id, int width, int height);
    // pointer: where the zoom box was clicked, in desktop coordinates; the window zooms on that screen.
    Q_INVOKABLE void zoom(qulonglong id, QPointF pointer = QPointF(qQNaN(), qQNaN()));
    // pointer: where the click was, in desktop coordinates; its screen is the one filled.
    Q_INVOKABLE void fillScreen(qulonglong id, QPointF pointer = QPointF(qQNaN(), qQNaN()));
    Q_INVOKABLE void closeWindow(qulonglong id);
    Q_INVOKABLE void closeActiveWindow(qulonglong expected = 0);
    bool canCloseActiveWindow() const;
    qulonglong activeWindowId() const { return m_state.active.window ? m_state.active.window->value : 0; }
    int menuBarHeight() const { return platinumMenuBarHeight; }
    // The current screen is the front window's, else the one under the pointer (Sway's focused
    // output). Command-1…9 show a workspace there; Command-Control-1…9 move the front window
    // (with its dialogs) to one; Alt-Tab / Alt-Shift-Tab go to the next / previous one with windows.
    int shownWorkspace() const;
    Q_INVOKABLE void showWorkspace(int workspace);
    Q_INVOKABLE void moveWindowToWorkspace(int workspace);
    // `shellWindows`: the desktop's own open windows, {screen, workspace, name} (WorkspaceMember.qml).
    Q_INVOKABLE void cycleWorkspace(int step, const QVariantList &shellWindows = {});
    QVariantMap screenWorkspaces() const;
    Q_INVOKABLE QString screenAt(const QRectF &rect) const;
    // Shows a workspace on a named screen: a desktop window waiting there was chosen.
    Q_INVOKABLE void showWorkspaceOn(const QString &screen, int workspace);
    // The Control Strip's Workspaces menu: {number, shown, applications: [names]} for 1-9.
    Q_INVOKABLE QVariantList workspaceMenu(const QVariantList &shellWindows = {}) const;
    Q_INVOKABLE void hideApplication();
    Q_INVOKABLE void hideOtherApplications();
    Q_INVOKABLE void showAllApplications();
    Q_INVOKABLE void requestQuitActiveApplication();
    Q_INVOKABLE void beginMenu();
    Q_INVOKABLE void endMenu();
    Q_INVOKABLE void launchFinder(QString path = {});
    Q_INVOKABLE void showFinder();
    Q_INVOKABLE void launchTerminal();
    Q_INVOKABLE void launchPuzzle();
    Q_INVOKABLE void launchSnapshot();
    Q_INVOKABLE void launchAppStore();
    Q_INVOKABLE void launchTrash();
    // A trusted .desktop launcher on the desktop (the user's own and executable).
    void launchDesktopFile(const QString &path);
    // The reason goes in the journal, so an unexpected Log Out can be traced to what asked for it.
    Q_INVOKABLE void quitSession(const QString &reason = QStringLiteral("Log Out from the Special menu"));
    // Restart Desktop (Lily Hewitt, 2026-11-12): an update takes effect without Log Out. The
    // applications are asked to close as at Log Out; the desktop then exits with
    // RestartDesktopExit, the session supervisor starts a new one without Log In, and it reopens
    // the applications (and `shellWindows`, the desktop's own open windows by action name).
    Q_INVOKABLE void restartDesktop(const QStringList &shellWindows = {});
    static constexpr int RestartDesktopExit = 75;
    // Whether the session supervisor starts a new desktop (an older one, still running from before
    // the update, would end the session): it says so in PLATINUM_DESKTOP_RESTART.
    static bool restartDesktopAvailable();
    // Called once the new desktop is up: reopens what restartDesktop() wrote down.
    void reopenAfterRestart();
    // Game Mode (docs/game-mode.md): the applications close as for Restart Desktop, the desktop
    // exits with GameModeExit, the supervisor runs the chosen game alone with Gamescope, and a new
    // desktop reopens them afterwards. Profiles live in <profile>/game-profiles.json.
    static constexpr int GameModeExit = 76;
    static bool gameModeAvailable();
    Q_INVOKABLE QVariantMap gameProfiles() const;
    Q_INVOKABLE QString saveGameProfile(const QString &id, const QVariantMap &profile);
    Q_INVOKABLE bool deleteGameProfile(const QString &id);
    Q_INVOKABLE void launchGameMode(const QString &id, const QStringList &shellWindows = {});
    // Memory now, what the desktop and its applications use (freed by Game Mode), and the GPU's.
    Q_INVOKABLE QVariantMap gameModeResources() const;
    // What the last game did (the supervisor writes it when the game ends).
    Q_INVOKABLE QVariantMap lastGame() const;
    // After an update the App Store, a program of its own, closes and opens on the new version,
    // unless it is working (it refuses to close then, and is new the next time it opens).
    void reopenUpdatedPrograms();
    // Restart and Shut Down end the session as Log Out does, then ask logind.
    Q_INVOKABLE void sleepComputer();
    Q_INVOKABLE void lockScreen();
    Q_INVOKABLE void restartComputer();
    Q_INVOKABLE void shutDownComputer();
    bool powerAvailable() const;
    Q_INVOKABLE QVariantMap snapshot() const;
    // Window menu: the active application's windows, by title (Finder's when the desktop is active).
    Q_INVOKABLE QVariantList windowMenu() const;
    // Application menu ▸ Open On Display: the monitor an application's new windows open on,
    // remembered by its app ID and the monitor's EDID (application-displays.json).
    Q_INVOKABLE QVariantList launchDisplayOptions(qulonglong window) const;
    Q_INVOKABLE bool setLaunchDisplay(qulonglong window, const QString &output);
    Q_INVOKABLE QString aboutThisComputer() const;
    Q_INVOKABLE QVariantMap computerInformation() const;
    // True once, on a new account's first login: the installer leaves a marker for the Help Center.
    Q_INVOKABLE bool takeWelcome();
    // Games and X11 programs can lock or confine the pointer (relative-pointer/pointer-constraints).
    Q_INVOKABLE bool pointerCaptureAvailable() const;
    bool pointerCaptured() const;
    // The release chord: free a locked or confined pointer until the next click in a window.
    Q_INVOKABLE void releasePointerCapture();
    QObject *notifications() const;
    QObject *statusItems() const;
    Q_INVOKABLE bool idleInhibitAvailable() const;
    bool idleInhibited() const;
    QVariantList recentApplications() const { return m_recentApplications; }
    QVariantList recentDocuments();
    Q_INVOKABLE QString recentDocumentsFolder();
    Q_INVOKABLE bool clearRecentDocuments();
    void attachShell(QWaylandXdgShell *shell);
    void setX11Bridge(X11Bridge *bridge);
    void initializeWallet();
    // pkexec (Software Update) and fprintd (Fingerprints) ask for a password through the
    // session's polkit agent.
    void startAuthenticationAgent();
    int authenticationLayer() const { return m_authenticationLayer; }
    qulonglong authenticationApplication() const { return m_authenticationApplication; }
    // The agents to try, first installed wins. Tests substitute a probe client.
    void setAuthenticationAgents(QStringList agents) { m_authenticationAgents = std::move(agents); }
    // Only a validated host topology may be applied. This changes shell policy,
    // never physical outputs; the session controller owns hardware transactions.
    void setDisplayLayout(const DisplayLayout &layout);
    QRect primaryDisplayRect() const { return effectiveDisplayLayout().primaryRect(); }
    DisplayLayout effectiveDisplayLayout() const;
    QVariantList displayOutputs() const;
    bool displayArrangementAvailable() const;
    bool displayRequestBusy() const;
    // Asks the session supervisor to make a connected display the main one. The desktop moves
    // when the supervisor publishes the new topology, not when this returns.
    Q_INVOKABLE bool requestPrimaryDisplay(const QString &name);
    bool useAllDisplays() const { return m_useAllDisplays; }
    // Saved for the next login; the current session keeps its displays.
    Q_INVOKABLE bool setUseAllDisplays(bool all);
    // Monitor names, displays that are off and a waiting change, from the published topology.
    void setDisplayDetails(const DisplayDetails &details);
    bool displaySwitchingAvailable() const;
    QVariantList displaysOff() const { return m_displayDetails.available; }
    bool displayChangePending() const { return m_displayDetails.pending; }
    QVariantList displayMirrors() const { return m_displayDetails.mirrors; }
    Q_INVOKABLE bool setDisplayMirroring(bool on);
    // Turns a connected display on or off now; the change then waits for keepDisplayChange().
    Q_INVOKABLE bool setDisplayOn(const QString &name, bool on);
    // Resolution (refresh in mHz), rotation (normal, 90, 180, 270) and size (scale) of a display
    // that is on: applied at once, then waiting for keepDisplayChange() like On and Off.
    Q_INVOKABLE bool setDisplayMode(const QString &name, int width, int height, int refresh);
    Q_INVOKABLE bool setDisplayRotation(const QString &name, const QString &transform);
    Q_INVOKABLE bool setDisplayScale(const QString &name, double scale);
    // Arrange: where a display sits beside the others (logical coordinates of its top-left corner).
    Q_INVOKABLE bool setDisplayPosition(const QString &name, int x, int y);
    Q_INVOKABLE bool keepDisplayChange();
    Q_INVOKABLE bool revertDisplayChange();
    // Launched applications use the user's own settings folders (~/.config and so on) and the
    // normal Firefox profile, instead of the private session profile. Off by default; the
    // installed launcher turns it on.
    void setNormalApplicationSettings(bool normal) { m_normalApplicationSettings = normal; }
    bool normalApplicationSettings() const { return m_normalApplicationSettings; }
    const frankenstein::policy::State &policyState() const
    {
        return m_state;
    }
  signals:
    // The desktop's own windows to open again after Restart Desktop, by action name.
    void reopenShellWindows(const QStringList &actions);
    // Log Out, or Restart Desktop (RestartDesktopExit) once the applications have closed: the
    // program ends with this status (main.cpp).
    void sessionEnded(int exitCode);
    void hostScaleChanged();
    void displayLayoutChanged();
    void menuBarHeightChanged();
    void displayRequestChanged();
    void useAllDisplaysChanged();
    void contextChanged();
    void focusWindow(qulonglong id);
    void focusDesktop();
    void shellMenuKeyPressed();
    void shellMenuNavigation(int key);
    void errorOccurred(QString message);
    void openWithRequested(QString document);
    void controlPanelRequested(QString action);
    void nativeDragChanged();
    void windowMoveChanged();
    void desktopDropTargetChanged();
    void recentApplicationsChanged();
    void recentDocumentsChanged();
    void launcherItemsChanged();
    void personalStripIconsChanged();
    void pointerCaptureChanged();
    void idleInhibitionChanged();

  private:
    bool eventFilter(QObject *, QEvent *) override;
    void forgetClient(QWaylandClient *);
    void removeUnclaimedApplication(frankenstein::policy::ApplicationId);
    QString applicationDisplayName(const QString &key, const QString &title) const;
    QRect preferredLaunchDisplay(const QString &appId) const;
    void createWindow(QWaylandXdgToplevel *, QWaylandXdgSurface *);
    void updateWindowRelationship(ManagedWindow *);
    void retireWindow(ManagedWindow *);
    void dispatch(frankenstein::policy::Event);
    void synchronize();
    void setFullScreen(ManagedWindow *window, bool fullScreen, QWaylandOutput *requested = nullptr);
    bool oversizedFixedWindow(const ManagedWindow *window) const;
    QRect requestedScreen(QWaylandOutput *output) const;
    // The live output presenting that screen rectangle, else the default output.
    QWaylandOutput *outputForScreen(const QRect &screen) const;
    QRect windowScreen(const ManagedWindow *window) const;
    QPoint popUpPosition(const ManagedWindow *window) const;
    void placePopUp(ManagedWindow *window);
    void refitFullScreens();
    void rescueRestoredWindow(ManagedWindow *window);
    QList<QWaylandXdgToplevel::State> configureStates(const ManagedWindow *window) const;
    ManagedWindow *find(qulonglong id) const;
    bool launch(QString program, QStringList arguments, QString directory = {},
                bool existingApplicationSettings = false);
    void drainDocumentRequests();
    void queueClientFlush();
    void startDropReceiver();
    bool routeNativeDrag(QPointF position, Qt::KeyboardModifiers modifiers);
    // A browser tab being dragged out of its window: the desktop is no target for it.
    static bool browserTabDrag(const QStringList &types);
    // A tab let go over nothing: its browser's next new window opens there (on that display).
    void rememberTabDetach(QPointF point);
    // A drag released (mouse button or finger lifted) at position; desktop: over the desktop.
    void beginNativeDrop(QPoint position, bool desktop);
    ManagedWindow *desktopDropWindowAt(QPointF point, QPointF *local = nullptr) const;
    QWaylandQuickCompositor *m_compositor;
    QQuickView *m_view;
    std::size_t currentScreen() const;
    QString windowMonitor(frankenstein::policy::WindowId id) const;
    QVariantMap applicationMenuEntry(frankenstein::policy::ApplicationId id, const QVariantList &workspaces,
                                     bool shown, bool active) const;
    qulonglong monitorWindow(const QString &output) const;
    void updateMonitorContexts();
    void selectMenuProvider(MenuBroker *broker, ManagedWindow *active);
    QHash<QString, qulonglong> m_monitorSelection;
    QHash<QString, MenuBroker *> m_monitorBrokers;
    QList<qulonglong> m_focusHistory;
    QString m_keyboardMonitor;
    QString m_lastFocusOutput;
    qulonglong m_lastFocusWindow = 0;
    void updateScreens(const DisplayLayout &layout);
    std::optional<DisplayLayout> m_displayLayout;
    DisplayDetails m_displayDetails;
    QString m_displayRequestFailure;
    bool requestDisplaySetting(const QString &name, const QByteArray &setting, const QString &failure);
    SessionControl *m_sessionControl = nullptr;
    PowerControl *m_power = nullptr;
    RemovableMedia *m_removableMedia = nullptr;
    HandheldDaemon *m_handheld = nullptr;
    FingerprintService *m_fingerprints = nullptr;
    CameraSwitch *m_camera = nullptr;
    StartupDisk *m_startupDisk = nullptr;
    EraseDisk *m_eraseDisk = nullptr;
    Speech *m_speech = nullptr;
    Locations *m_locations = nullptr;
    SystemSounds *m_systemSounds = nullptr;
    StartupItems *m_startupItems = nullptr;
    LocaleSettings *m_localeSettings = nullptr;
    MemoryInfo *m_memoryInfo = nullptr;
    FileSearch *m_fileSearch = nullptr;
    SystemProfile *m_systemProfile = nullptr;
    std::optional<PowerControl::Action> m_pendingPower;
    void endSession();
    bool m_normalApplicationSettings = false;
    PointerConstraints *m_pointerConstraints = nullptr;
    NotificationServer *m_notifications = nullptr;
    StatusItems *m_statusItems = nullptr;
    IdleInhibition *m_idle = nullptr;
    QString m_workspace, m_profile, m_stateFile;
    QFileSystemWatcher *m_launcherWatcher = nullptr;
    bool m_useAllDisplays = false;
    QJsonObject m_launchDisplayRules;
    frankenstein::policy::State m_state;
    QPointF m_movePointerOrigin;
    qulonglong m_clientMoveWindow = 0;
    quint64 m_clientMoveGeneration = 0;
    std::shared_ptr<WindowMoveSnapshot> m_moveSnapshot;
    bool m_movePreviewVisible = false;
    void captureMoveOutline();
    QPointer<QQuickItem> m_shellMoveItem;
    QRect m_shellMoveRect;
    QPointF m_shellMoveOrigin;
    QList<QMetaObject::Connection> m_shellMoveConnections;
    void endShellWindowMove(bool commit);
    void updateWindowMove(QPointF pointer);
    QList<ManagedWindow *> m_windows;
    QMap<QString, frankenstein::policy::ApplicationId> m_applicationIds;
    QMap<qulonglong, QString> m_applicationNames;
    QMap<QWaylandClient *, QSet<qulonglong>> m_clientApplications;
    QMap<QWaylandSurface *, QPair<QString, QString>> m_menuEndpoints;
    MenuBroker *m_broker;
    DesktopItems *m_desktopItems;
    ApplicationCatalog *m_catalog;
    mutable QHash<QString, QUrl> m_applicationIconCache;
    AppearanceSettings *m_appearance;
    InputSettings *m_input = nullptr;
    EnergySettings *m_energy = nullptr;
    MenuShortcuts *m_menuShortcuts = nullptr;
    FinderPreferences *m_finderPreferences = nullptr;
    StickyNotes *m_stickies = nullptr;
    NotePad *m_notePad = nullptr;
    Scrapbook *m_scrapbook = nullptr;
    KeyCaps *m_keyCaps = nullptr;
    // "input apply" and "energy apply" wait while another supervisor request is answered.
    QList<QByteArray> m_supervisorPending;
    void requestSupervisor(const QByteArray &command);
    void sendPendingSupervisorRequest();
    void applyKeyboard();
    QObject *m_screenshots;
    QObject *m_systemControls;
    QObject *m_assetImporter = nullptr;
    QObject *m_softwareUpdate = nullptr;
    QObject *m_printers = nullptr;
    PrintService *m_printing = nullptr;
    QObject *m_keychains = nullptr;
    QObject *m_audio;
    QObject *m_bluetooth;
    QObject *m_wifi;
    QObject *m_alertSounds;
    InterfaceSounds *m_interfaceSounds;
    QObject *m_startupSound;
    BatteryStatus *m_battery;
    QString m_personalAssets;
    QObject *m_clipboard = nullptr;
    // Applications that asked to come forward without the right (Mac OS 9's ◆), until activated.
    QSet<quint64> m_wantsAttention;
    ApplicationAttention *m_attention = nullptr;
    ManagedWindow *windowForSurface(QWaylandSurface *surface) const;
    bool m_shellMenuOpen = false;
    int m_swallowedMenuKey = 0; // the closing key, whose release is swallowed too
    struct DocumentRequest
    {
        QString path;
        bool chooseApplication;
    };
    QList<DocumentRequest> m_pendingDocuments;
    bool m_documentsQueued = false;
    frankenstein::policy::ApplicationId m_desktopApplication;
    qulonglong m_nextApp = 0, m_nextWindow = 0, m_nextTracking = 0;
    bool m_quitting = false, m_allowExit = false, m_restartingDesktop = false, m_enteringGameMode = false;
    bool noteOpenApplications(const QStringList &shellWindows);
    bool m_flushQueued = false;
    bool m_synchronizationDeferred = false;
    QSet<qulonglong> m_shellModals;
    bool m_shellMenuKeyboardMode = false;
    qulonglong m_nextShellModal = 0;
    QStringList m_authenticationAgents{"/usr/lib/polkit-kde-authentication-agent-1",
                                       "/usr/lib/polkit-gnome/polkit-gnome-authentication-agent-1",
                                       "/usr/bin/lxqt-policykit-agent",
                                       "/usr/lib/mate-polkit/polkit-mate-authentication-agent-1"};
    int m_authenticationLayer = 0;
    bool m_passwordBoxShowing = false;
    QSet<quint64> m_authenticationApplications;
    qulonglong m_authenticationApplication = 0;
    bool authenticationAgentClient(qint64 pid) const;
    QProcess *m_dropProcess = nullptr;
    X11Bridge *m_x11 = nullptr; // Owner outlives manager and renderer retirement.
    WalletActivation *m_wallet = nullptr;
    bool m_walletRequested = false;
    void configureWalletEnvironment();
    void drainPendingLaunches();
    struct PendingLaunch {
        QString program;
        QStringList arguments;
        QString directory;
        bool existingSettings;
    };
    QList<PendingLaunch> m_pendingLaunches;
    // Tracks buffer attachment/commit lifecycle in production; bounded data-
    // device diagnostics are enabled only by FRANKENSTEIN_NATIVE_TEST.
    wl_protocol_logger *m_dropTrace = nullptr;
    int m_dropTraceMessages = 0;
    bool m_retiringDropReceiver = false;
    QPointer<QWaylandSurface> m_dropSurface;
    // The drag in progress has a client or the desktop under it.
    bool m_nativeDragHasTarget = false;
    struct TabDetach
    {
        qint64 pid = 0;
        QPoint at;
        QElapsedTimer since;
    } m_tabDetach;
    QPointer<QWaylandSurface> m_dragOrigin;
    QPoint m_nativeDragPosition, m_pendingDropPosition;
    bool m_nativeDragging = false, m_nativeDragCopy = false;
    bool m_nativeDragOnDesktop = false;
    bool m_pendingDesktopDrop = false, m_pendingDropCopy = false;
    qint64 m_pendingDropSourcePid = 0;
    QPointer<QWaylandSurface> m_pendingDropSource;
    qulonglong m_dropGeneration = 0;
    qulonglong m_desktopDropWindow = 0;
    QVariantList m_recentApplications; // Apple menu > Recent Applications, newest first
    void rememberRecentApplication(const QString &id);
    void rememberRecentDocument(const QString &path);
    QFileSystemWatcher *m_recentDocumentsWatcher = nullptr;
};
