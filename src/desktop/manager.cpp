#include "manager.hpp"
#include "window_move_outline.hpp"
#include "scroll_bar_art.hpp"
#include "applications/desktop_entry.hpp"
#include "finder/favorites.hpp"
#include "finder/recent_documents.hpp"
#include <unistd.h>
#include <set>
#include "appearance_settings.hpp"
#include "system_controls.hpp"
#include "audio_service.hpp"
#include "asset_importer.hpp"
#include "software_update.hpp"
#include "printer_selector.hpp"
#include "keychain_service.hpp"
#include "bluetooth.hpp"
#include "wifi.hpp"
#include "alert_sounds.hpp"
#include "interface_sounds.hpp"
#include "applications/application_appearance.hpp"
#include "applications/emulator_launch.hpp"
#include "applications/application_catalog.hpp"
#include "applications/launch_environment.hpp"
#include "client_surface_item.hpp"
#include "desktop_items.hpp"
#include "document_service.hpp"
#include "keyboard_broadcast.hpp"
#include "attention.hpp"
#include "clipboard.hpp"
#include "data_control.hpp"
#include "gtk_shell.hpp"
#include "primary_selection.hpp"
#include "command_keys.hpp"
#include <QQmlProperty>
#include <QCursor>
#include "computer_info.hpp"
#include "client_cursors.hpp"
#include "session_control.hpp"
#include "icon_store.hpp"
#include <QBuffer>
#include "idle_inhibition.hpp"
#include "notifications.hpp"
#include "status_items.hpp"
#include <QQmlEngine>
#include "host_pointer.hpp"
#include "pointer_constraints.hpp"
#include "screenshot_service.hpp"
#include "note_pad.hpp"
#include "scrapbook.hpp"
#include "key_caps.hpp"
#include "finder/file_drag.hpp"
#include "menu_broker.hpp"
#include "surface_client.hpp"
#include "x11_bridge.hpp"
#include "wallet_activation.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSysInfo>
#include <QLocale>
#include <QJsonObject>
#include <QJsonArray>
#include <QMouseEvent>
#include <QQmlContext>
#include <QSaveFile>
#include <QUuid>
#include <QScopedValueRollback>
#include <QTimer>
#include <QWaylandClient>
#include <QWaylandDrag>
#include <QWaylandKeymap>
#include <QWaylandPointer>
#include <QWaylandQuickItem>
#include <QWaylandQuickOutput>
#include <QWaylandSeat>
#include <QWaylandSurface>
#include <algorithm>
#include <QRegularExpression>
#include <memory>
#include <qqml.h>
#include <utility>
#include <wayland-server-core.h>

using namespace frankenstein::policy;
bool ManagedWindow::modal() const
{
    return top && (top->isModal() || (xdg && GtkShell::surfaceModal(xdg->surface())));
}
NativeManager::NativeManager(QWaylandQuickCompositor *c, QQuickView *v, QString root,
                             QString profile, QString stateFile, QStringList applicationDirectories,
                             QObject *parent)
    : QAbstractListModel(parent), m_compositor(c), m_view(v),
      m_workspace(QDir(root).absolutePath()), m_profile(QDir(profile).absolutePath()),
      m_stateFile(std::move(stateFile))
{
    static const int clientSurfaceType =
        qmlRegisterType<ClientSurfaceItem>("Frankenstein", 1, 0, "NativeClientSurfaceItem");
    Q_UNUSED(clientSurfaceType);
    registerScrollBarArt();
    // Platinum's own password box first (Lily Hewitt, 2026-11-14: "make the polkit more 9.2.2 style");
    // KDE's and the others stay as the fallback when it is not installed.
    m_authenticationAgents.prepend(QCoreApplication::applicationDirPath() + "/platinum-authentication-agent");
    m_state.session = {qulonglong(QDateTime::currentMSecsSinceEpoch())};
    QDir().mkpath(m_profile);
    {
        // The Monitors panel's saved choice (see setUseAllDisplays); anything else means one display.
        QFile displays(m_profile + "/displays.json");
        if (!QFileInfo(displays.fileName()).isSymLink() && displays.open(QIODevice::ReadOnly) &&
            displays.size() <= 16384)
            m_useAllDisplays =
                QJsonDocument::fromJson(displays.readAll()).object().value("mode").toString() == "extend";
    }
    {
        QFile rules(m_profile + "/application-displays.json");
        if (!QFileInfo(rules.fileName()).isSymLink() && rules.open(QIODevice::ReadOnly) &&
            rules.size() <= 64 * 1024)
            m_launchDisplayRules = QJsonDocument::fromJson(rules.readAll()).object();
    }
    m_appearance = new AppearanceSettings(m_profile, this);
    m_input = new InputSettings(m_profile, this);
    m_energy = new EnergySettings(m_profile, this);
    m_menuShortcuts = new MenuShortcuts(m_profile, this);
    m_finderPreferences = new FinderPreferences(m_profile, this);
    m_stickies = new StickyNotes(m_profile, this);
    m_notePad = new NotePad(m_profile, this);
    m_scrapbook = new Scrapbook(m_profile, this);
    m_keyCaps = new KeyCaps(this);
    m_keyCaps->setLayout(m_input->layout());
    m_screenshots = new ScreenshotService(m_view, this);
    m_systemControls = new SystemControls(QCoreApplication::applicationDirPath()+"/system_controls.py", this);
    m_audio = new AudioService(QCoreApplication::applicationDirPath()+"/audio_controls.py", this);
    // Only a real session talks to the host's BlueZ. Native tests run against a private or
    // blocked system bus; without one they must never register a pairing agent on the host.
    const bool hostBluetooth = c != nullptr && (qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST") != "1" ||
                                                qEnvironmentVariableIsSet("DBUS_SYSTEM_BUS_ADDRESS"));
    // Inside another desktop (a window in KDE), that desktop keeps answering pairing questions.
    m_bluetooth = new BluetoothService(hostBluetooth ? QDBusConnection::systemBus() : QDBusConnection(QString()),
                                       qEnvironmentVariable("PLATINUM_LOGIN_SESSION") == "1", this);
    // Under the same rule: tests never register a password agent with the host's iwd.
    m_wifi = new WifiService(hostBluetooth ? QDBusConnection::systemBus() : QDBusConnection(QString()), this);
    // And it never puts the host to sleep or shuts it down.
    // Handheld Daemon's own local API for the Control Strip's Handheld module; tests never reach the
    // host's daemon (no token file), so they can never change its TDP or controller mode.
    // Native tests may point it at a fake daemon ("URL TOKENFILE"); nothing else can.
    const auto handheldEndpoint = desktopHandheldEndpoint(c != nullptr, QProcessEnvironment::systemEnvironment());
    m_handheld = new HandheldDaemon(handheldEndpoint.base, handheldEndpoint.tokenFile, this);
    connect(m_handheld, &HandheldDaemon::failed, this, &NativeManager::errorOccurred);
    m_handheld->refresh();
    // Fingers and fingerprint login: the host's fprintd and pkexec only in a real session; native
    // tests may name a stand-in helper, which then runs without pkexec.
    const bool nativeTest = qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST") == "1";
    m_fingerprints = new FingerprintService(
        hostBluetooth ? QDBusConnection::systemBus() : QDBusConnection(QString()),
        nativeTest ? qEnvironmentVariable("FRANKENSTEIN_FINGERPRINT_HELPER")
                   : QCoreApplication::applicationDirPath() + "/platinum-fingerprint-login",
        nativeTest ? QStringList() : QStringList{"pkexec"}, this);
    // The Camera switch: its root helper through pkexec only in a real session, so no test can ever
    // switch the host's camera; tests name a stand-in, which runs without pkexec.
    const bool hostCamera = c != nullptr && !nativeTest;
    m_camera = new CameraSwitch(hostCamera ? QCoreApplication::applicationDirPath() + "/platinum-webcam"
                                           : qEnvironmentVariable("FRANKENSTEIN_WEBCAM_HELPER"),
                                hostCamera ? QStringList{"pkexec"} : QStringList(), this);
    m_camera->refresh();
    // Mac sounds only: the same, with its own root helper.
    m_systemSounds = new SystemSounds(hostCamera ? QCoreApplication::applicationDirPath() + "/platinum-system-sounds"
                                                 : qEnvironmentVariable("FRANKENSTEIN_SYSTEM_SOUNDS_HELPER"),
                                      hostCamera ? QStringList{"pkexec"} : QStringList(), this);
    // Startup Disk: the same, with its own root helper; tests name a stand-in for it.
    m_startupDisk = new StartupDisk(hostCamera ? QCoreApplication::applicationDirPath() + "/platinum-startup-disk"
                                               : qEnvironmentVariable("FRANKENSTEIN_STARTUP_DISK_HELPER"),
                                    hostCamera ? QStringList{"pkexec"} : QStringList(), this);
    // Erase Disk: the same, with its own root helper; tests name a stand-in for it.
    m_eraseDisk = new EraseDisk(hostCamera ? QCoreApplication::applicationDirPath() + "/platinum-erase-disk"
                                           : qEnvironmentVariable("FRANKENSTEIN_ERASE_DISK_HELPER"),
                                hostCamera ? QStringList{"pkexec"} : QStringList(), this);
    // Speech: espeak-ng in a real session; tests name a stand-in, so no test speaks aloud.
    m_speech = new Speech(m_profile, hostCamera ? QStringLiteral("espeak-ng") : qEnvironmentVariable("FRANKENSTEIN_SPEECH_PROGRAM"),
                          {}, this);
    // Extensions Manager. Tests name their own folders, so no test reads or starts the host's items.
    {
        const auto system = QProcessEnvironment::systemEnvironment();
        const auto folders = qEnvironmentVariable("FRANKENSTEIN_AUTOSTART_DIRS");
        m_startupItems = new StartupItems(m_profile,
                                          folders.isEmpty() && !nativeTest && c != nullptr ? StartupItems::standardDirectories(system)
                                                                           : folders.split(':', Qt::SkipEmptyParts),
                                          {"PlatinumReality", "Frankenstein"}, system, this);
    }
    // Numbers and Text. Tests name their own file and locales, so none touches the host's locale.conf.
    {
        const auto system = QProcessEnvironment::systemEnvironment();
        const bool host = qEnvironmentVariable("FRANKENSTEIN_LOCALES").isEmpty() && !nativeTest && c != nullptr;
        m_localeSettings = new LocaleSettings(
            host ? LocaleSettings::standardFile(system) : m_profile + "/locale.conf",
            host ? LocaleSettings::installedLocales() : qEnvironmentVariable("FRANKENSTEIN_LOCALES").split(':', Qt::SkipEmptyParts),
            system, this);
    }
    // Memory. Tests name a folder holding proc/meminfo, proc/swaps and proc/mounts.
    {
        const auto fixture = qEnvironmentVariable("FRANKENSTEIN_MEMORY_ROOT");
        m_memoryInfo = new MemoryInfo(fixture.isEmpty() ? QString() : fixture, "/tmp", this);
    }
    // Sherlock: the Finder's own disk (the workspace) and its mounted drives; in the whole session,
    // where the Finder opens items anywhere, also the data disks mounted from fstab.
    m_fileSearch = new FileSearch(m_workspace, FinderPlaces::diskName(m_profile), FinderPlaces::volumes, this,
                                  FinderPlaces::wholeComputer ? QString("/proc/self/mountinfo") : QString());
    // Apple System Profiler. Tests name a folder of etc/, proc/ and sys/ fixtures.
    m_systemProfile = new SystemProfile(qEnvironmentVariable("FRANKENSTEIN_PROFILE_ROOT"), this);
    m_power = new PowerControl(hostBluetooth ? QDBusConnection::systemBus() : QDBusConnection(QString()), this);
    // Location Manager: its time zone through systemd-timedated, never from a test.
    m_locations = new Locations(m_profile, hostBluetooth ? QDBusConnection::systemBus() : QDBusConnection(QString()), this);
    connect(m_power, &PowerControl::lockFailed, this, &NativeManager::errorOccurred);
    connect(m_power, &PowerControl::finished, this, [this](bool ok, const QString &error)
            {
                const bool ending = m_pendingPower && *m_pendingPower != PowerControl::Action::Sleep;
                m_pendingPower.reset();
                if (ok && ending)
                {
                    m_allowExit = true;
                    QCoreApplication::quit();
                    return;
                }
                if (ending)
                    m_quitting = false;
                if (!ok)
                    emit errorOccurred(error);
            });
    // Alerts make sound only in a real session; tests and previews flash the menu bar instead, so
    // no test ever plays through the host's speakers. Personal sounds: <data>/platinum-reality/assets.
    const bool audible = c != nullptr && qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST") != "1";
    auto data = qEnvironmentVariable("XDG_DATA_HOME");
    if (!QDir::isAbsolutePath(data))
        data = QDir::homePath() + "/.local/share";
    m_personalAssets = data + "/platinum-reality/assets";
    auto *importer = new AssetImporter(QCoreApplication::applicationDirPath() + "/import-macos9-assets.py",
                                       m_personalAssets, this);
    connect(importer, &AssetImporter::finished, this, &NativeManager::personalStripIconsChanged);
    m_assetImporter = importer;
    // The release key: the installed package's, or the copy beside a development build.
    const auto appDir = QCoreApplication::applicationDirPath();
    const auto keyring = QFileInfo::exists(appDir + "/release-keys.gpg")
        ? appDir + "/release-keys.gpg" : QString("/usr/share/platinum-reality/release-keys.gpg");
    auto *softwareUpdate = new SoftwareUpdate(appDir + "/platinum-software-update", keyring,
                                              m_profile + "/software-update.json", this);
    m_softwareUpdate = softwareUpdate;
    connect(softwareUpdate, &SoftwareUpdate::installFinished, this, &NativeManager::reopenUpdatedPrograms);
    // CUPS's own tools; tests name stand-ins.
    m_printers = new PrinterSelector(qEnvironmentVariable("FRANKENSTEIN_LPSTAT", "lpstat"),
                                     qEnvironmentVariable("FRANKENSTEIN_LPOPTIONS", "lpoptions"), this);
    m_printing = new PrintService(m_profile, m_printers, qEnvironmentVariable("FRANKENSTEIN_LP", "lp"), this);
    connect(m_printing, &PrintService::errorOccurred, this, &NativeManager::errorOccurred);
    m_keychains = new KeychainService(QDBusConnection::sessionBus(), this);
    // The real battery only in a real session, like sound; tests may name a fake sysfs tree.
    m_battery = new BatteryStatus(qEnvironmentVariable("FRANKENSTEIN_POWER_SUPPLY_ROOT",
                                                       audible ? "/sys/class/power_supply" : ""), this);
    auto *alerts = new AlertSounds(m_profile, data + "/platinum-reality/assets",
                                   audible ? QString("/usr/bin/pw-play") : QString(), this);
    m_alertSounds = alerts;
    m_startupSound = new StartupSound(m_profile, data + "/platinum-reality/assets",
                                      audible ? QString("/usr/bin/pw-play") : QString(), this);
    m_interfaceSounds = new InterfaceSounds(m_profile, data + "/platinum-reality/assets",
                                            audible ? QString("/usr/bin/pw-play") : QString(),
                                            [alerts] { return alerts->volume(); }, this);
    connect(m_appearance, &AppearanceSettings::errorOccurred, this, &NativeManager::errorOccurred);
    // General Controls ▸ Menu Bar Size: the bar the desktop draws and the space windows keep clear.
    const auto updateMenuBarHeight = [this] {
        const int height = qRound(platinumMenuBarBaseHeight * m_appearance->general().value("barSize").toInt() / 100.0);
        if (height == platinumMenuBarHeight)
            return;
        platinumMenuBarHeight = height;
        emit menuBarHeightChanged();
    };
    connect(m_appearance, &AppearanceSettings::changed, this, updateMenuBarHeight);
    updateMenuBarHeight();
    m_catalog = new ApplicationCatalog(std::move(applicationDirectories), m_workspace, m_profile,
                                       QCoreApplication::applicationDirPath(), this);
    connect(m_catalog, &ApplicationCatalog::refreshed, this, &NativeManager::drainDocumentRequests);
    connect(m_catalog, &ApplicationCatalog::refreshed, this, &NativeManager::refreshApplicationIcons);
    connect(m_catalog, &ApplicationCatalog::refreshed, this, &NativeManager::launcherItemsChanged); // Which are applications.
    connect(this, &NativeManager::contextChanged, this, &NativeManager::drainDocumentRequests);
    if (m_compositor)
        new DesktopDocumentService(this);
    m_broker = new MenuBroker(c != nullptr, this);
    m_desktopItems = new DesktopItems(m_workspace, m_profile, this, m_view->size());
    connect(m_desktopItems, &DesktopItems::errorOccurred, this, &NativeManager::errorOccurred);
    connect(m_desktopItems, &DesktopItems::dragChanged, this,
            [this]
            {
                if (!m_desktopItems->dragging())
                    updateDesktopDragTarget(-1, -1);
            });
    connect(m_desktopItems, &DesktopItems::openRequested, this,
            [this](const QString &kind, const QString &path)
            {
                if (kind == "trash")
                {
                    launchTrash();
                    return;
                }
                if (kind == "launcher")
                {
                    launchDesktopFile(path);
                    return;
                }
                FileOperations operations(m_workspace, FinderPlaces::trashFor(m_profile), FinderPlaces::volumes);
                if (operations.readableDirectory(path))
                {
                    launchFinder(path);
                    return;
                }
                requestOpenDocument(path);
            });
    {
        // Apple menu > Recent Applications. Bounded, validated, profile-local.
        QFile recent(m_profile + "/recent-applications.json");
        if (recent.open(QIODevice::ReadOnly) && recent.size() <= 128 * 1024)
            for (const auto &value : QJsonDocument::fromJson(recent.readAll()).array())
            {
                const auto entry = value.toObject();
                if (entry.value("id").isString() && entry.value("name").isString() &&
                    m_recentApplications.size() < 99)
                    m_recentApplications.push_back(QVariantMap{
                        {"id", entry.value("id").toString().left(512)},
                        {"name", entry.value("name").toString().left(256)}});
            }
    }
    m_desktopApplication = {++m_nextApp};
    m_applicationIds.insert("org.frankenstein.Finder", m_desktopApplication);
    m_applicationNames[m_desktopApplication.value] = "Finder";
    dispatch(RegisterApplication{m_desktopApplication, true});
    dispatch(ActivateDesktop{m_desktopApplication});
    m_moveSnapshot = std::make_shared<WindowMoveSnapshot>();
    m_view->engine()->addImageProvider("window-move", new WindowMoveOutlineProvider(m_moveSnapshot));
    m_view->installEventFilter(this);
    connect(this, &NativeManager::displayLayoutChanged, this, [this] { endShellWindowMove(false); });
    connect(this, &NativeManager::contextChanged, this, [this] {
        if (shellModal() || menuOpen())
            endShellWindowMove(false);
    });
    // Command editing keys in the shell's own text fields (command_keys.hpp).
    m_view->installEventFilter(new ShellTextCommands(this));
    // Display requests go to the private session supervisor; absent outside that session.
    m_sessionControl = new SessionControl(this);
    connect(m_sessionControl, &SessionControl::busyChanged, this, &NativeManager::displayRequestChanged);
    connect(m_sessionControl, &SessionControl::finished, this, [this](bool ok, const QVariantMap &)
            {
                if (!ok && !m_displayRequestFailure.isEmpty())
                    emit errorOccurred(m_displayRequestFailure);
                if (!m_supervisorPending.isEmpty())
                    QTimer::singleShot(0, this, &NativeManager::sendPendingSupervisorRequest);
            });
    connect(m_input, &InputSettings::errorOccurred, this, &NativeManager::errorOccurred);
    connect(m_input, &InputSettings::saved, this, [this] { requestSupervisor("input apply\n"); });
    connect(m_energy, &EnergySettings::errorOccurred, this, &NativeManager::errorOccurred);
    connect(m_menuShortcuts, &MenuShortcuts::errorOccurred, this, &NativeManager::errorOccurred);
    connect(m_finderPreferences, &FinderPreferences::errorOccurred, this, &NativeManager::errorOccurred);
    connect(m_stickies, &StickyNotes::errorOccurred, this, &NativeManager::errorOccurred);
    // Typing is saved a moment later; quitting the desktop saves at once (~StickyNotes).
    connect(qApp, &QCoreApplication::aboutToQuit, m_stickies, &StickyNotes::saveNow);
    connect(m_notePad, &NotePad::errorOccurred, this, &NativeManager::errorOccurred);
    connect(m_scrapbook, &Scrapbook::errorOccurred, this, &NativeManager::errorOccurred);
    connect(qApp, &QCoreApplication::aboutToQuit, m_notePad, &NotePad::saveNow);
    connect(m_energy, &EnergySettings::saved, this, [this] { requestSupervisor("energy apply\n"); });
    connect(m_input, &InputSettings::changed, this, &NativeManager::applyKeyboard);
    // Flash drives: mounted as they are plugged in only in the whole session (a desktop in a window
    // leaves that to the desktop around it), and, like Bluetooth, never from a test's host bus.
    m_removableMedia = new RemovableMedia(hostBluetooth ? QDBusConnection::systemBus() : QDBusConnection(QString()),
                                          m_sessionControl->available(), this);
    connect(m_removableMedia, &RemovableMedia::mounted, m_desktopItems, &DesktopItems::refresh);
    connect(m_removableMedia, &RemovableMedia::ejected, m_desktopItems, &DesktopItems::refresh);
    connect(m_removableMedia, &RemovableMedia::failed, this, &NativeManager::errorOccurred);
    connect(m_eraseDisk, &EraseDisk::erased, m_removableMedia, &RemovableMedia::rescan);
    connect(m_eraseDisk, &EraseDisk::erased, m_desktopItems, &DesktopItems::refresh);
    const auto refitFullScreen = [this] { refitFullScreens(); emit displayLayoutChanged(); };
    connect(m_view, &QWindow::widthChanged, this, refitFullScreen);
    connect(m_view, &QWindow::heightChanged, this, refitFullScreen);
    connect(m_view, &QWindow::screenChanged, this,
            [this] { QTimer::singleShot(0, this, &NativeManager::hostScaleChanged); });
    if (m_compositor)
    {
        auto *gtk = new GtkShell(m_compositor, this);
        connect(gtk, &GtkShell::modalityChanged, this, [this](QWaylandSurface *surface) {
            if (auto *window = windowForSurface(surface)) updateWindowRelationship(window);
        });
        connect(gtk, &GtkShell::bellRung, this, [this] {
            if (auto *sounds = qobject_cast<AlertSounds *>(m_alertSounds)) sounds->play();
        });
        new KeyboardBroadcast(m_compositor, this);
        applyKeyboard();
        auto *clipboard = new Clipboard(m_compositor, this);
        m_clipboard = clipboard;
        new DataControl(m_compositor, clipboard, this);
        new PrimarySelection(m_compositor, this);
        auto *attention = m_attention = new ApplicationAttention(m_compositor, this);
        // A granted request brings the window forward; any other marks its application.
        connect(attention, &ApplicationAttention::activationGranted, this, [this](QWaylandSurface *surface) {
            if (auto *window = windowForSurface(surface); window && !shellModal())
                activate(window->id(), true);
        });
        connect(attention, &ApplicationAttention::attentionRequested, this, [this](QWaylandSurface *surface) {
            auto *window = windowForSurface(surface);
            const auto record = window ? m_state.windows.find(window->identity) : m_state.windows.end();
            if (record == m_state.windows.end() || m_state.active.application == record->second.application)
                return;
            m_wantsAttention.insert(record->second.application.value);
            emit contextChanged();
        });
        // The bell is the alert sound, or a menu-bar flash when alerts are silent.
        connect(attention, &ApplicationAttention::bellRung, this, [this] {
            if (auto *sounds = qobject_cast<AlertSounds *>(m_alertSounds))
                sounds->play();
        });
        new ClientCursors(m_compositor, this);
        // Applications on the session bus: tray items and notifications, with their images
        // served to QML as image://platinum/...
        auto icons = std::make_shared<IconStore>();
        m_view->engine()->addImageProvider("platinum", new IconStoreProvider(icons));
        m_notifications = new NotificationServer(true, icons, this);
        // Acting on an alert lets its application come forward.
        m_notifications->setActivationTokens([attention = QPointer<ApplicationAttention>(m_attention)] {
            return attention ? attention->grantedToken() : QString();
        });
        m_statusItems = new StatusItems(true, icons, this);
        m_idle = new IdleInhibition(m_compositor, m_view, true, this);
        connect(m_idle, &IdleInhibition::inhibitedChanged, this, &NativeManager::idleInhibitionChanged);
        const auto updateIdlePreference = [this] { m_idle->setUserKeepsAwake(m_appearance->keepScreenAwake()); };
        connect(m_appearance, &AppearanceSettings::changed, m_idle, updateIdlePreference);
        updateIdlePreference();
        if (!m_notifications->registered())
            qWarning("Notifications are unavailable: another server owns org.freedesktop.Notifications.");
        if (!m_statusItems->registered())
            qWarning("Tray items are unavailable: another host owns org.kde.StatusNotifierWatcher.");
        m_pointerConstraints = new PointerConstraints(m_compositor, new HostPointer(m_view, this), this);
        connect(m_pointerConstraints, &PointerConstraints::capturedChanged, this,
                &NativeManager::pointerCaptureChanged);
        // Menus, modal dialogs and desktop drags need the pointer: deactivate any capture.
        const auto permitCapture = [this]
        { m_pointerConstraints->setPermitted(!shellModal() && !menuOpen() && !m_nativeDragging && !windowMoveActive()); };
        connect(this, &NativeManager::contextChanged, this, permitCapture);
        connect(this, &NativeManager::nativeDragChanged, this, permitCapture);
        connect(this, &NativeManager::windowMoveChanged, this, permitCapture);
        connect(m_compositor, &QWaylandCompositor::surfaceCreated, this,
                [this](QWaylandSurface *surface)
                {
                    // Public API has a subsurface-position signal but no getter.
                    // Capture it before first mapping, without private Qt headers.
                    surface->setProperty("frankensteinSubsurfacePosition", QPointF());
                    connect(surface, &QWaylandSurface::subsurfacePositionChanged, this,
                            [surface](const QPoint &position)
                            {
                                surface->setProperty("frankensteinSubsurfacePosition",
                                                     QPointF(position));
                            });
                });
        m_dropTrace = wl_display_add_protocol_logger(
                m_compositor->display(),
                [](void *data, wl_protocol_logger_type direction,
                   const wl_protocol_logger_message *message)
                {
                    auto *manager = static_cast<NativeManager *>(data);
                    const QByteArray interface = wl_resource_get_class(message->resource);
                    if(interface=="wl_surface" && direction==WL_PROTOCOL_LOGGER_REQUEST) {
                        auto *surface=QWaylandSurface::fromResource(message->resource);
                        if(!surface) return;
                        const QByteArrayView operation(message->message->name);
                        if(operation=="attach")
                            surface->setProperty("platinumPendingNullBuffer",!message->arguments[0].o);
                        else if(operation=="commit") {
                            const auto pending=surface->property("platinumPendingNullBuffer");
                            if(pending.isValid()) {
                                surface->setProperty("platinumCommittedNullBuffer",pending);
                                surface->setProperty("platinumPendingNullBuffer",QVariant());
                            }
                        }
                        return;
                    }
                    if(qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST")!="1") return;
                    if (!interface.startsWith("wl_data_") || manager->m_dropTraceMessages >= 200)
                        return;
                    ++manager->m_dropTraceMessages;
                    pid_t pid = 0;
                    wl_client_get_credentials(wl_resource_get_client(message->resource), &pid,
                                              nullptr, nullptr);
                    // Names and peer IDs only: never print MIME payloads, paths or tokens.
                    const auto operation = QByteArrayView(message->message->name);
                    const bool mimeArgument =
                        (interface == "wl_data_source" && operation == "offer") ||
                        (interface == "wl_data_offer" &&
                         (operation == "offer" || operation == "receive"));
                    const char *format = "-";
                    if (mimeArgument && message->arguments_count > 0 && message->arguments[0].s)
                    {
                        const auto mime = QByteArrayView(message->arguments[0].s);
                        format = mime == finderDragMime                          ? "drag-token"
                                 : mime == finderFileUrlsMime                    ? "owned-file-urls"
                                 : mime == "text/uri-list"                       ? "standard-urls"
                                 : mime == "application/vnd.portal.filetransfer" ? "portal-files"
                                                                                 : "other";
                    }
                    qInfo("Drop transport %s %s.%s peer=%d format=%s",
                          direction == WL_PROTOCOL_LOGGER_REQUEST ? "request" : "event",
                          interface.constData(), message->message->name, int(pid), format);
                },
                this);
        auto *drag = m_compositor->defaultSeat()->drag();
        connect(drag, &QWaylandDrag::dragStarted, this,
                [this, drag]
                {
                    m_dragOrigin = drag->origin();
                    m_nativeDragging = bool(m_dragOrigin);
                    m_pendingDesktopDrop = false;
                    ++m_dropGeneration;
                    const auto generation = m_dropGeneration;
                    if (qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST")=="1")
                        qInfo("Drop started generation=%llu origin=%d", generation,
                              int(liveSurfaceClientPid(m_dragOrigin)));
                    if (m_dragOrigin)
                        connect(m_dragOrigin, &QObject::destroyed, this,
                                [this, drag, generation]
                                {
                                    if (!m_nativeDragging || generation != m_dropGeneration)
                                        return;
                                    drag->cancelDrag();
                                    drag->drop();
                                    m_nativeDragging = false;
                                    m_pendingDesktopDrop = false;
                                    m_desktopItems->clearExternalDrag();
                                    emit nativeDragChanged();
                                    queueClientFlush();
                                });
                    emit nativeDragChanged();
                });
        connect(drag, &QWaylandDrag::iconChanged, this,
                [this, drag]
                {
                    if (!drag->origin())
                    {
                        m_nativeDragging = false;
                        m_dragOrigin.clear();
                        m_desktopItems->clearExternalDrag();
                    }
                    emit nativeDragChanged();
                });
        QTimer::singleShot(0, this, &NativeManager::startDropReceiver);
    }
}
NativeManager::~NativeManager()
{
    if (m_dropTrace)
        wl_protocol_logger_destroy(std::exchange(m_dropTrace, nullptr));
    m_retiringDropReceiver = true;
    // This helper has no user documents. Retire only this process we started;
    // ordinary applications keep their existing save/cancel shutdown policy.
    if (m_dropProcess && m_dropProcess->state() != QProcess::NotRunning)
    {
        m_dropProcess->terminate();
        if (!m_dropProcess->waitForFinished(1000))
        {
            m_dropProcess->kill();
            m_dropProcess->waitForFinished(1000);
        }
    }
}
void NativeManager::startDropReceiver()
{
    if (!m_compositor || m_dropProcess)
        return;
    m_dropProcess = new QProcess(this);
    m_dropProcess->setProcessEnvironment(nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(), QString::fromUtf8(m_compositor->socketName()),
        m_profile, QCoreApplication::applicationDirPath() + "/plugins"));
    m_dropProcess->setProgram(QCoreApplication::applicationDirPath() +
                              "/frankenstein-drop-receiver");
    connect(m_dropProcess, &QProcess::readyReadStandardError, this,
            [this]
            {
                const auto output = m_dropProcess->readAllStandardError();
                if (m_dropTrace && m_dropTraceMessages < 200)
                {
                    ++m_dropTraceMessages;
                    qInfo().noquote() << "Drop receiver:" << QString::fromUtf8(output.left(4096));
                }
            });
    connect(m_dropProcess, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error)
            {
                if (!m_retiringDropReceiver && !m_quitting && error == QProcess::FailedToStart)
                    emit errorOccurred("The desktop drop receiver could not start: " +
                                       m_dropProcess->errorString());
                // Unexpected exits are reported by finished(). Our own SIGTERM
                // during teardown is expected and is not a startup failure.
            });
    connect(m_dropProcess, &QProcess::finished, this,
            [this](int, QProcess::ExitStatus)
            {
                if (!m_retiringDropReceiver && !m_quitting)
                    emit errorOccurred("The desktop drop receiver stopped. Restart the nested "
                                       "session to restore folder-to-desktop drops.");
            });
    m_dropProcess->start();
}
QObject *NativeManager::nativeDragIcon() const
{
    return m_nativeDragging && m_compositor ? m_compositor->defaultSeat()->drag()->icon() : nullptr;
}
namespace
{
QQuickItem *visualChild(QQuickItem *item, const QString &name)
{
    if (!item)
        return nullptr;
    if (item->objectName() == name)
        return item;
    for (auto *child : item->childItems())
        if (auto *found = visualChild(child, name))
            return found;
    return nullptr;
}
bool executableIs(qint64 pid, const QString &binary)
{
    const auto expected =
        QFileInfo(QCoreApplication::applicationDirPath() + '/' + binary).canonicalFilePath();
    return pid > 0 && !expected.isEmpty() &&
           QFileInfo(QString("/proc/%1/exe").arg(pid)).symLinkTarget() == expected;
}
} // namespace
ManagedWindow *NativeManager::desktopDropWindowAt(QPointF point, QPointF *local) const
{
    if (!m_compositor || shellModal() || menuOpen())
        return nullptr;
    auto windows = m_windows;
    std::sort(windows.begin(), windows.end(), [](auto *a, auto *b) { return a->z > b->z; });
    for (auto *window : windows)
    {
        if (!window->shown())
            continue;
        auto *frame = visualChild(m_view->rootObject(), "frame-" + QString::number(window->id()));
        if (!frame || !frame->contains(frame->mapFromScene(point)))
            continue;
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualChild(frame, "client-" + QString::number(window->id())));
        if (window->collapsed() || window->shadeInMotion || !client ||
            !client->contains(client->mapFromScene(point)) ||
            !executableIs(liveSurfaceClientPid(client->surface()), "frankenstein-finder"))
            return nullptr; // Never drop through covering chrome or another application.
        if (local)
            *local = client->mapToSurface(client->mapFromScene(point));
        return window;
    }
    return nullptr;
}
void NativeManager::updateDesktopDragTarget(int x, int y)
{
    auto *target = m_desktopItems->dragging() ? desktopDropWindowAt({qreal(x), qreal(y)}) : nullptr;
    const auto id = target ? target->id() : 0;
    if (m_desktopDropWindow != id)
    {
        m_desktopDropWindow = id;
        emit desktopDropTargetChanged();
    }
}
void NativeManager::finishDesktopDrag(int x, int y, bool copy)
{
    if (!m_desktopItems->dragging())
        return;
    QPointF local;
    auto *target = desktopDropWindowAt({qreal(x), qreal(y)}, &local);
    m_desktopDropWindow = 0;
    emit desktopDropTargetChanged();
    if (!target)
    {
        QVariant overWindow;
        QMetaObject::invokeMethod(m_view->rootObject(), "isWindowPoint",
                                  Q_RETURN_ARG(QVariant, overWindow), Q_ARG(QVariant, x),
                                  Q_ARG(QVariant, y));
        if (overWindow.toBool() || shellModal() || menuOpen())
            m_desktopItems->cancelDrag();
        else
            m_desktopItems->finishDrag(x, y, copy);
        return;
    }
    auto *surface = target->xdg ? target->xdg->surface() : nullptr;
    if (!surface || !surface->resource() || !m_desktopItems->beginWindowDrop(copy))
    {
        m_desktopItems->cancelDrag();
        return;
    }
    const auto fail = [this](const QString &error)
    { m_desktopItems->completeWindowDrop({}, error); };
    const auto pid = liveSurfaceClientPid(surface);
    const auto surfaceId = wl_resource_get_id(surface->resource());
    const auto service =
        "org.frankenstein.Finder.p" +
        QString::fromLatin1(
            QCryptographicHash::hash(
                (QFileInfo(m_workspace).canonicalFilePath() + '\n' + m_profile).toUtf8(),
                QCryptographicHash::Sha256)
                .toHex()
                .left(24));
    const auto bus = QDBusConnection::sessionBus();
    auto *interface = bus.interface();
    if (!interface)
    {
        fail("The folder connection is unavailable. No files were transferred.");
        return;
    }
    const QDBusReply<QString> owner = interface->serviceOwner(service);
    const QDBusReply<uint> ownerPid =
        owner.isValid() ? interface->servicePid(owner.value()) : QDBusReply<uint>();
    if (!owner.isValid() || !ownerPid.isValid() || qint64(ownerPid.value()) != pid)
    {
        fail("The folder connection changed. No files were transferred.");
        return;
    }
    auto message = QDBusMessage::createMethodCall(owner.value(), "/Finder",
                                                  "org.frankenstein.Finder", "DropDirectory");
    message << surfaceId << qRound(local.x()) << qRound(local.y());
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(message, 1500), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, safeSurface = QPointer(surface), pid, id = target->id()]
            {
                const QDBusPendingReply<QString> reply = *watcher;
                watcher->deleteLater();
                auto *window = find(id);
                if (reply.isError() || !safeSurface || !safeSurface->resource() || !window ||
                    !window->xdg || window->xdg->surface() != safeSurface ||
                    liveSurfaceClientPid(safeSurface) != pid || reply.value().size() > 4096)
                {
                    m_desktopItems->completeWindowDrop(
                        {}, "The folder did not accept the drop. No files were transferred.");
                    return;
                }
                m_desktopItems->completeWindowDrop(reply.value());
            });
}
void NativeManager::beginNativeDrop(QPoint position, bool desktop)
{
    m_pendingDesktopDrop = desktop;
    m_pendingDropPosition = position;
    m_pendingDropCopy = m_nativeDragCopy;
    m_pendingDropSourcePid = liveSurfaceClientPid(m_dragOrigin);
    m_pendingDropSource = m_dragOrigin;
    const auto generation = ++m_dropGeneration;
    if (qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST")=="1")
        qInfo("Drop release generation=%llu desktop=%d pointer=%d origin=%d", generation,
              desktop, m_compositor->defaultSeat()->pointer()->isButtonPressed(),
              int(m_pendingDropSourcePid));
    QTimer::singleShot(0, this,
                       [this, generation]
                       {
                           if (m_dropGeneration != generation)
                               return;
                           m_nativeDragging = false;
                           m_dragOrigin.clear();
                           m_desktopItems->clearExternalDrag();
                           emit nativeDragChanged();
                       });
    QTimer::singleShot(5000, this,
                       [this, generation]
                       {
                           if (m_dropGeneration == generation && m_pendingDesktopDrop)
                           {
                               m_pendingDesktopDrop = false;
                               auto *seat = m_compositor->defaultSeat();
                               seat->drag()->cancelDrag();
                               seat->drag()->drop();
                               if (seat->pointer()->isButtonPressed())
                                   seat->sendMouseReleaseEvent(Qt::LeftButton);
                               releaseDeferredTouch(seat, m_pendingDropSource);
                               queueClientFlush();
                               emit errorOccurred(
                                   "The desktop did not receive the file drop. The pending "
                                   "transfer was cancelled.");
                           }
                       });
}
bool NativeManager::browserTabDrag(const QStringList &types)
{
    // Firefox's own tab type; Chromium's tab strip drags carry its own as well.
    return types.contains("application/x-moz-tabbrowser-tab") || types.contains("application/x-chromium-tab");
}
void NativeManager::rememberTabDetach(QPointF point)
{
    if (m_nativeDragHasTarget || !browserTabDrag(dragOfferedTypes(m_compositor->defaultSeat())))
        return;
    m_tabDetach.pid = liveSurfaceClientPid(m_dragOrigin);
    m_tabDetach.at = point.toPoint();
    m_tabDetach.since.start();
}
bool NativeManager::routeNativeDrag(QPointF point, Qt::KeyboardModifiers modifiers)
{
    auto *drag = m_compositor->defaultSeat()->drag();
    m_nativeDragPosition = point.toPoint();
    m_nativeDragCopy = !executableIs(liveSurfaceClientPid(m_dragOrigin), "frankenstein-finder") ||
                       bool(modifiers & (Qt::AltModifier | Qt::ControlModifier));
    QWaylandSurface *target = nullptr;
    QPointF local;
    bool desktopTarget = false;
    if (!shellModal() && !menuOpen())
    {
        // Public pick handles client popups. Inactive windows have a first-click
        // activation shield, so also resolve their content by desktop z order.
        auto *output = qobject_cast<QWaylandQuickOutput *>(m_compositor->defaultOutput());
        auto *picked =
            output ? qobject_cast<QWaylandQuickItem *>(output->pickClickableItem(point)) : nullptr;
        if (picked && picked->surface() && picked->isVisible() && picked->isEnabled())
        {
            target = picked->surface();
            local = picked->mapToSurface(picked->mapFromScene(point));
        }
        else
        {
            auto windows = m_windows;
            std::sort(windows.begin(), windows.end(), [](auto *a, auto *b) { return a->z > b->z; });
            bool overWindow = false;
            for (auto *window : windows)
            {
                if (!window->shown())
                    continue;
                auto *frame =
                    visualChild(m_view->rootObject(), "frame-" + QString::number(window->id()));
                if (!frame || !frame->contains(frame->mapFromScene(point)))
                    continue;
                overWindow = true;
                auto *client = qobject_cast<QWaylandQuickItem *>(
                    visualChild(frame, "client-" + QString::number(window->id())));
                if (!window->collapsed() && !window->shadeInMotion && client &&
                    client->contains(client->mapFromScene(point)))
                {
                    target = client->surface();
                    local = client->mapToSurface(client->mapFromScene(point));
                }
                break;
            }
            // A browser tab dragged out of its window (Lily Hewitt, 2026-11-12: a Firefox tab dragged
            // to her other monitor wouldn't come away) is no file for the desktop: with nothing
            // under it, the browser opens it in a new window where it was let go.
            if (!overWindow && !m_desktopItems->busy() && m_dropSurface &&
                m_dropSurface->hasContent() && !browserTabDrag(dragOfferedTypes(m_compositor->defaultSeat())))
            {
                QVariant allowed;
                QMetaObject::invokeMethod(m_view->rootObject(), "isDesktopDropPoint",
                                          Q_RETURN_ARG(QVariant, allowed),
                                          Q_ARG(QVariant, point.x()), Q_ARG(QVariant, point.y()));
                if (allowed.toBool())
                {
                    target = m_dropSurface;
                    local = point;
                    desktopTarget = true;
                }
            }
        }
    }
    if (target && !liveSurfaceClientPid(target))
    {
        target = nullptr;
        desktopTarget = false;
    }
    if (desktopTarget)
        m_desktopItems->externalDragAt(qRound(point.x()), qRound(point.y()));
    else
        m_desktopItems->clearExternalDrag();
    if (m_dropTrace && desktopTarget != m_nativeDragOnDesktop)
        qInfo("Drop desktop target=%d; target peer=%d", desktopTarget,
              int(liveSurfaceClientPid(target)));
    m_nativeDragOnDesktop = desktopTarget;
    m_nativeDragHasTarget = target != nullptr;
    emit nativeDragChanged();
    // Explicit null focus on desktop chrome/outside. Qt's built-in Quick route
    // updates client targets only, otherwise retaining the previous offer.
    drag->dragMove(target, local);
    queueClientFlush();
    return desktopTarget;
}
bool NativeManager::receiveDesktopDrop(uint receiverPid, QStringList paths, QString token)
{
    if (qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST")=="1")
        qInfo("Drop decoded peer=%u files=%lld token=%d pending=%d modal=%d menu=%d", receiverPid,
              qint64(paths.size()), !token.isEmpty(), m_pendingDesktopDrop, shellModal(),
              menuOpen());
    if (!m_dropProcess || qint64(receiverPid) != m_dropProcess->processId() ||
        !m_pendingDesktopDrop || shellModal() || menuOpen())
        return false;
    m_pendingDesktopDrop = false;
    // MIME has been decoded by the receiving client before releasing the
    // source's pointer state or acknowledging completion. Releasing earlier
    // could retire an older-protocol source before its pipe was read.
    if (m_compositor->defaultSeat()->pointer()->isButtonPressed())
        m_compositor->defaultSeat()->sendMouseReleaseEvent(Qt::LeftButton);
    releaseDeferredTouch(m_compositor->defaultSeat(), m_pendingDropSource);
    queueClientFlush();
    // Complete only the matching owned source after MIME decoding. Qt's public
    // data-device v1 API has no cross-process finished notification. A stale
    // acknowledgement must not cancel a later drag in the same Finder.
    if (!token.isEmpty() && token.size() <= 64 &&
        executableIs(m_pendingDropSourcePid, "frankenstein-finder"))
    {
        const auto bus = QDBusConnection::sessionBus();
        if (auto *interface = bus.interface())
        {
            const QDBusReply<QStringList> names = interface->registeredServiceNames();
            if (names.isValid())
                for (const auto &name : names.value())
                {
                    if (!name.startsWith("org.frankenstein.Finder.p"))
                        continue;
                    const QDBusReply<uint> pid = interface->servicePid(name);
                    if (!pid.isValid() || qint64(pid.value()) != m_pendingDropSourcePid)
                        continue;
                    auto message = QDBusMessage::createMethodCall(
                        name, "/Finder", "org.frankenstein.Finder", "FinishFileDrag");
                    message << token;
                    bus.asyncCall(message, 5000);
                    break;
                }
        }
    }
    activateDesktop();
    if (paths.isEmpty())
    {
        emit errorOccurred(
            "The drop did not contain supported local files. No file operation was started.");
        return false;
    }
    return m_desktopItems->receiveFiles(std::move(paths), m_pendingDropPosition, m_pendingDropCopy);
}
QObject *NativeManager::menuBroker() const
{
    return m_broker;
}
QObject *NativeManager::desktopItems() const
{
    return m_desktopItems;
}
QObject *NativeManager::applicationCatalog() const
{
    return m_catalog;
}
QObject *NativeManager::input() const
{
    return m_input;
}
QObject *NativeManager::energy() const
{
    return m_energy;
}
QObject *NativeManager::menuShortcuts() const
{
    return m_menuShortcuts;
}
QObject *NativeManager::printing() const
{
    return m_printing;
}
QObject *NativeManager::stickies() const
{
    return m_stickies;
}
QObject *NativeManager::notePad() const
{
    return m_notePad;
}
QObject *NativeManager::scrapbook() const
{
    return m_scrapbook;
}
QObject *NativeManager::keyCaps() const
{
    return m_keyCaps;
}
void NativeManager::requestSupervisor(const QByteArray &command)
{
    // Outside the managed session (tests, a desktop in a window) there is no supervisor: the
    // file is saved for the next login and nothing else happens. The supervisor rereads the
    // whole file, so one waiting request of each kind is enough.
    if (!m_sessionControl || !m_sessionControl->available())
        return;
    if (!m_supervisorPending.contains(command))
        m_supervisorPending.append(command);
    sendPendingSupervisorRequest();
}
void NativeManager::sendPendingSupervisorRequest()
{
    if (m_supervisorPending.isEmpty() || m_sessionControl->busy())
        return;
    const auto command = m_supervisorPending.takeFirst();
    m_displayRequestFailure = command.startsWith("energy") ? "The Energy Saver setting could not be applied."
                                                           : "The keyboard or mouse setting could not be applied.";
    if (!m_sessionControl->request(command))
        m_supervisorPending.prepend(command);
}
void NativeManager::applyKeyboard()
{
    if (m_input && m_keyCaps)
        m_keyCaps->setLayout(m_input->layout());
    // Wayland applications repeat keys themselves, at the rate and delay the compositor gives, and
    // turn key codes into text with its keymap: the layout in use ("ch(fr)": layout ch, variant fr).
    auto *seat = m_compositor ? m_compositor->defaultSeat() : nullptr;
    auto *keyboard = seat ? seat->keyboard() : nullptr;
    if (!keyboard || !m_input)
        return;
    keyboard->setRepeatDelay(quint32(m_input->repeatDelay()));
    keyboard->setRepeatRate(quint32(m_input->repeatRate()));
    const auto layout = m_input->layout();
    const auto open = layout.indexOf('(');
    if (auto *keymap = seat->keymap())
    {
        keymap->setLayout(open > 0 ? layout.left(open) : layout);
        keymap->setVariant(open > 0 ? layout.mid(open + 1, layout.size() - open - 2) : QString());
    }
}
QObject *NativeManager::appearance() const
{
    return m_appearance;
}
QObject *NativeManager::screenshots() const
{
    return m_screenshots;
}
bool NativeManager::readableDocument(const QString &path) const
{
    return FileOperations(m_workspace, FinderPlaces::trashFor(m_profile), FinderPlaces::volumes).readableFile(path);
}
void NativeManager::requestOpenDocument(QString path, bool chooseApplication)
{
    FileOperations operations(m_workspace, FinderPlaces::trashFor(m_profile), FinderPlaces::volumes);
    if (!operations.readableFile(path))
    {
        emit errorOccurred("This document is unavailable or outside the selected workspace.");
        return;
    }
    path = QFileInfo(path).absoluteFilePath();
    if (m_pendingDocuments.size() >= 64)
    {
        emit errorOccurred("Finish opening the pending documents before opening more.");
        return;
    }
    if (std::none_of(
            m_pendingDocuments.begin(), m_pendingDocuments.end(), [&](const auto &request)
            { return request.path == path && request.chooseApplication == chooseApplication; }))
        m_pendingDocuments.push_back({path, chooseApplication});
    if (!m_catalog->ready())
        m_catalog->refresh();
    drainDocumentRequests();
}
void NativeManager::drainDocumentRequests()
{
    if (m_documentsQueued || m_pendingDocuments.isEmpty() || !m_catalog->ready() || shellModal())
        return;
    m_documentsQueued = true;
    QTimer::singleShot(0, this,
                       [this]
                       {
                           m_documentsQueued = false;
                           if (m_pendingDocuments.isEmpty() || shellModal())
                               return;
                           const auto request = m_pendingDocuments.takeFirst();
                           const auto preferred =
                               request.chooseApplication
                                   ? QString()
                                   : m_catalog->preferredApplication(request.path);
                           if (!preferred.isEmpty())
                               launchApplication(preferred, request.path);
                           else if (readableDocument(request.path))
                               emit openWithRequested(request.path);
                           else
                               emit errorOccurred("The pending document is no longer available.");
                           drainDocumentRequests();
                       });
}
bool NativeManager::hasWebBrowser() const
{
    return !m_catalog->webBrowser().isEmpty();
}
bool NativeManager::searchInternet(const QString &words)
{
    const auto text = words.simplified();
    if (text.isEmpty() || text.size() > 1024 || shellModal())
        return false;
    const auto browser = m_catalog->webBrowser();
    if (browser.isEmpty())
    {
        emit errorOccurred("There is no web browser to search with. Install one with the App Store.");
        return false;
    }
    // Every character but letters, digits and -._~ is percent-encoded, "+" and "&" too.
    const QUrl address("https://duckduckgo.com/?q=" + QString::fromLatin1(QUrl::toPercentEncoding(text)), QUrl::StrictMode);
    const auto environment = nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(),
        m_compositor ? QString::fromUtf8(m_compositor->socketName()) : QString(), m_profile,
        QCoreApplication::applicationDirPath() + "/plugins");
    auto plan = m_catalog->launchPlan(browser, {address.toString(QUrl::FullyEncoded)}, environment);
    QString appearanceError;
    if (!plan || !adaptKnownEmulatorLaunch(plan, appearanceError) ||
        (!m_normalApplicationSettings && !prepareStyledApplication(plan, m_profile, appearanceError)))
    {
        emit errorOccurred(plan ? appearanceError : plan.error);
        return false;
    }
    if (!launch(plan.program, plan.arguments, plan.workingDirectory, plan.existingApplicationSettings))
        return false;
    rememberRecentApplication(browser);
    return true;
}
void NativeManager::launchApplication(QString id, QString document, bool remember)
{
    if (shellModal())
        return; // The picker releases its input token before invoking us.
    const auto panel = m_catalog->builtInAction(id);
    if (!panel.isEmpty())
    {
        if (!document.isEmpty() || remember)
        {
            emit errorOccurred("Control panels cannot open documents.");
            return;
        }
        emit controlPanelRequested(panel);
        rememberRecentApplication(id);
        return;
    }
    FileOperations operations(m_workspace, FinderPlaces::trashFor(m_profile), FinderPlaces::volumes);
    if (!document.isEmpty() && !operations.readableFile(document))
    {
        emit errorOccurred("This document is unavailable or outside the selected workspace.");
        return;
    }
    // Workspace .desktop files stay inert even when a user chooses Open With.
    if (document.endsWith(".desktop", Qt::CaseInsensitive) &&
        id != "org.frankenstein.Editor.desktop")
    {
        emit errorOccurred("Application entry files can be inspected in Editor.");
        return;
    }
    const auto environment = nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(),
        m_compositor ? QString::fromUtf8(m_compositor->socketName()) : QString(), m_profile,
        QCoreApplication::applicationDirPath() + "/plugins");
    auto plan = m_catalog->launchPlan(
        id, document.isEmpty() ? QStringList{} : QStringList{document}, environment);
    if (!plan)
    {
        emit errorOccurred(plan.error);
        return;
    }
    QString appearanceError;
    if (!adaptKnownEmulatorLaunch(plan, appearanceError)) {
        emit errorOccurred(appearanceError);
        return;
    }
    // The private Firefox profile only applies to the private application settings.
    if (!m_normalApplicationSettings && !prepareStyledApplication(plan, m_profile, appearanceError))
    {
        emit errorOccurred(appearanceError);
        return;
    }
    const bool launched =
        launch(plan.program, plan.arguments, plan.workingDirectory, plan.existingApplicationSettings);
    if (launched)
    {
        rememberRecentApplication(id);
        if (!document.isEmpty())
            rememberRecentDocument(document);
    }
    if (launched && remember && !document.isEmpty())
    {
        QString error;
        if (!m_catalog->rememberApplication(id, document, error))
            emit errorOccurred(error);
    }
}
void NativeManager::launchDesktopFile(const QString &path)
{
    // Checked again now, not only when the icon was listed: the user's own executable desktop
    // file inside the Desktop folder (KDE's rule); never a link or anyone else's file.
    const QFileInfo file(path);
    const auto desktop = QFileInfo(m_workspace + "/Desktop").canonicalFilePath();
    if (file.suffix() != "desktop" || !file.isFile() || file.isSymLink() || file.ownerId() != getuid() ||
        !file.permission(QFileDevice::ExeOwner) || file.size() > 64 * 1024 || desktop.isEmpty() ||
        QFileInfo(file.absolutePath()).canonicalFilePath() != desktop)
    {
        emit errorOccurred("This launcher is not trusted. Mark it executable to open it from the desktop.");
        return;
    }
    const auto environment = nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(),
        m_compositor ? QString::fromUtf8(m_compositor->socketName()) : QString(), m_profile,
        QCoreApplication::applicationDirPath() + "/plugins");
    const auto entry = frankenstein::applications::readDesktopEntry(file.absoluteFilePath(), file.fileName(), environment);
    if (!entry.unavailable.isEmpty())
    {
        emit errorOccurred(entry.unavailable);
        return;
    }
    const auto plan = frankenstein::applications::planLaunch(entry, {}, m_workspace, environment);
    if (!plan)
    {
        emit errorOccurred(plan.error);
        return;
    }
    launch(plan.program, plan.arguments, plan.workingDirectory, plan.existingApplicationSettings);
}
void NativeManager::selectMenuProvider(MenuBroker *broker, ManagedWindow *active)
{
    // Dialogs commonly have no menu endpoint. Resolve only through explicit,
    // same-application ancestry; app labels/PIDs alone never select a menu.
    auto *menuWindow = active;
    for (std::size_t depth = 0; menuWindow && depth < m_state.windows.size(); ++depth)
    {
        auto *candidate = menuWindow->xdg ? menuWindow->xdg->surface() : nullptr;
        const auto endpoint = m_menuEndpoints.value(candidate);
        if (!endpoint.first.isEmpty() && !endpoint.second.isEmpty())
            break;
        const auto current = m_state.windows.find(menuWindow->identity);
        if (current == m_state.windows.end() || !current->second.parent)
            break;
        auto *parent = find(current->second.parent->value);
        if (!parent ||
            m_state.windows.at(parent->identity).application != current->second.application)
            break;
        menuWindow = parent;
    }
    auto *surface = menuWindow && menuWindow->xdg ? menuWindow->xdg->surface() : nullptr;
    const auto endpoint = m_menuEndpoints.value(surface);
    const auto menuPid = liveSurfaceClientPid(surface);
    broker->select(menuWindow && menuPid ? menuWindow->id() : 0,
                     menuPid ? endpoint.first : QString(), menuPid ? endpoint.second : QString(),
                     menuPid);
    broker->setInteractionContext(active ? active->id() : 0,
                                    shellModal() ||
                                        (active && (active->modal() || active->shadeInMotion)));
}

QString NativeManager::windowMonitor(WindowId id) const
{
    if (!m_state.windows.contains(id))
        return {};
    auto screen = window_screen(m_state, id);
    // A dialog follows its family's actual fullscreen output, even if the
    // normal window geometry used when leaving fullscreen is on another one.
    auto root = id;
    while (const auto parent = m_state.windows.at(root).parent)
        root = *parent;
    const auto *window = find(root.value);
    if (window && window->fullScreen && !window->fullScreenGeometry.isEmpty())
    {
        const auto rect = window->fullScreenGeometry;
        screen = screen_of(m_state, {{rect.x(), rect.y()},
                                     {std::uint32_t(rect.width()), std::uint32_t(rect.height())}});
    }
    return QString::fromStdString(m_state.screens.at(screen).screen.name);
}

QString NativeManager::outputAt(int x, int y) const
{
    const auto screen = screen_of(m_state, {{x, y}, {1, 1}});
    return QString::fromStdString(m_state.screens.at(screen).screen.name);
}

QString NativeManager::focusedOutput() const
{
    if (m_state.active.window)
        return windowMonitor(*m_state.active.window);
    return QString::fromStdString(m_state.screens.at(currentScreen()).screen.name);
}
QString NativeManager::pointerOutput() const
{
    const auto layout = effectiveDisplayLayout();
    const auto pointer = layout.hostToDesktop(m_view->mapFromGlobal(QCursor::pos()).toPointF());
    if (!pointer || layout.mode() == DisplayLayout::Mode::Mirror)
        return layout.primary();
    for (const auto &output : layout.outputs())
        if (output.logical.contains(pointer->toPoint()))
            return output.name;
    return layout.primary();
}

qulonglong NativeManager::monitorWindow(const QString &output) const
{
    return m_monitorSelection.value(output);
}

void NativeManager::updateMonitorContexts()
{
    const auto active = activeWindowId();
    if (active && (m_focusHistory.isEmpty() || m_focusHistory.front() != active))
    {
        m_focusHistory.removeAll(active);
        m_focusHistory.prepend(active);
    }
    m_focusHistory.removeIf([&](auto id) { return !m_state.windows.contains(WindowId{id}); });
    if (m_state.screens.size() < 2)
    {
        for (auto *broker : std::as_const(m_monitorBrokers))
            broker->deleteLater();
        m_monitorBrokers.clear();
        m_monitorSelection.clear();
        m_lastFocusWindow = 0;
        m_lastFocusOutput.clear();
        return;
    }

    const auto activeOutput = active ? windowMonitor(WindowId{active}) : QString();
    if (active && (active != m_lastFocusWindow || activeOutput != m_lastFocusOutput))
    {
        m_keyboardMonitor = activeOutput;
        m_monitorSelection.insert(activeOutput, active);
    }
    m_lastFocusWindow = active;
    m_lastFocusOutput = activeOutput;
    const auto order = visible_order(m_state);
    QSet<QString> outputs;
    for (const auto &screen : m_state.screens)
    {
        const auto output = QString::fromStdString(screen.screen.name);
        outputs.insert(output);
        const auto eligible = [&](qulonglong id) {
            return id && m_state.windows.contains(WindowId{id}) && windowMonitor(WindowId{id}) == output &&
                   presentation(m_state, WindowId{id}) == Presentation::body;
        };
        const auto chosen = m_monitorSelection.find(output);
        // An explicit Finder selection (zero) remains until a window receives focus here.
        if (chosen == m_monitorSelection.end() || (chosen.value() && !eligible(chosen.value())))
        {
            const auto recent = std::find_if(m_focusHistory.cbegin(), m_focusHistory.cend(), eligible);
            const auto front = std::find_if(order.rbegin(), order.rend(), [&](auto id) { return eligible(id.value); });
            m_monitorSelection.insert(output, recent != m_focusHistory.cend() ? *recent :
                                               front != order.rend() ? front->value : 0);
        }
        auto *&broker = m_monitorBrokers[output];
        if (!broker)
            broker = new MenuBroker(m_compositor != nullptr, this, false);
        selectMenuProvider(broker, find(monitorWindow(output)));
    }
    for (auto it = m_monitorBrokers.begin(); it != m_monitorBrokers.end();)
        if (!outputs.contains(it.key()))
        {
            it.value()->deleteLater();
            m_monitorSelection.remove(it.key());
            it = m_monitorBrokers.erase(it);
        }
        else
            ++it;
}

QVariantMap NativeManager::monitorContext(const QString &output) const
{
    const auto selection = m_state.windows.find(WindowId{monitorWindow(output)});
    const auto window = selection == m_state.windows.end() ? 0 : qulonglong(selection->first.value);
    const auto *record = find(window);
    const auto active = window ? selection->second.application : ApplicationId{};
    QVariantList local;
    for (const auto id : m_state.applications_back_to_front)
    {
        const auto &windows = m_state.applications.at(id).windows_back_to_front;
        QVariantList workspaces;
        std::set<std::uint32_t> numbers;
        bool shown = false;
        for (auto candidate : windows)
            if (windowMonitor(candidate) == output)
            {
                numbers.insert(m_state.windows.at(candidate).workspace);
                shown = shown || on_shown_workspace(m_state, candidate);
            }
        if (numbers.empty())
            continue;
        for (auto number : numbers)
            workspaces.append(int(number));
        local.append(applicationMenuEntry(id, workspaces, shown, window && active == id));
    }
    return {{"window", window},
            {"broker", QVariant::fromValue(static_cast<QObject *>(m_monitorBrokers.value(output)))},
            {"applications", local},
            {"fullscreen", record && record->fullScreen},
            {"desktop", window == 0}};
}

bool NativeManager::activateMonitorWindow(const QString &output, qulonglong id)
{
    if (shellModal() || !id || windowMonitor(WindowId{id}) != output || !m_monitorBrokers.contains(output))
        return false;
    activate(id, true);
    return activeWindowId() == id;
}

void NativeManager::activateMonitorApplication(const QString &output, qulonglong id)
{
    const auto app = m_state.applications.find(ApplicationId{id});
    if (app == m_state.applications.end() || !m_monitorBrokers.contains(output))
        return;
    const auto local = [&](qulonglong candidate) {
        const auto window = m_state.windows.find(WindowId{candidate});
        return window != m_state.windows.end() && window->second.application == app->first &&
               windowMonitor(window->first) == output;
    };
    for (bool shownOnly : {true, false})
    {
        const auto eligible = [&](qulonglong candidate) {
            return local(candidate) && (!shownOnly || on_shown_workspace(m_state, WindowId{candidate}));
        };
        for (auto candidate : m_focusHistory)
            if (eligible(candidate))
            {
                activateMonitorWindow(output, candidate);
                return;
            }
        for (auto it = app->second.windows_back_to_front.rbegin(); it != app->second.windows_back_to_front.rend(); ++it)
            if (eligible(it->value))
            {
                activateMonitorWindow(output, it->value);
                return;
            }
    }
}

void NativeManager::hideMonitorApplication(const QString &output, bool others)
{
    if (shellModal() || !m_monitorBrokers.contains(output))
        return;
    const auto window = m_state.windows.find(WindowId{monitorWindow(output)});
    const auto selected = window == m_state.windows.end() ? m_desktopApplication : window->second.application;
    if (!others)
    {
        dispatch(HideApplication{selected});
        return;
    }
    std::vector<ApplicationId> ids;
    for (const auto &[id, application] : m_state.applications)
        if (id != selected && !application.hidden)
            ids.push_back(id);
    {
        QScopedValueRollback<bool> defer(m_synchronizationDeferred, true);
        for (auto id : ids)
            dispatch(HideApplication{id});
    }
    synchronize();
}

bool NativeManager::activateDesktopAt(int x, int y)
{
    return activateDesktopOn(outputAt(x, y));
}

bool NativeManager::activateDesktopOn(const QString &output)
{
    if (m_state.screens.size() < 2)
        return activateDesktop();
    if (shellModal() || !m_monitorBrokers.contains(output))
        return false;
    const auto result = transition(m_state, {m_state.session, ActivateDesktop{m_desktopApplication}});
    if (result.status == Status::rejected)
        return false;
    m_keyboardMonitor = output;
    m_monitorSelection.insert(output, 0);
    if (result.status == Status::no_change)
        synchronize();
    else
        dispatch(ActivateDesktop{m_desktopApplication});
    return desktopActive();
}

bool NativeManager::activateDesktop()
{
    if (shellModal())
        return false;
    dispatch(ActivateDesktop{m_desktopApplication});
    return desktopActive();
}
qulonglong NativeManager::beginShellModal()
{
    if (m_state.move)
        finishWindowMove(m_state.move->window.value, false);
    const auto token = ++m_nextShellModal;
    m_shellModals.insert(token);
    if (m_state.menu)
        endMenu();
    else
        synchronize();
    return token;
}
void NativeManager::endShellModal(qulonglong token)
{
    if (m_shellModals.remove(token))
        synchronize();
}
void NativeManager::setMenuEndpoint(QWaylandSurface *surface, QString service, QString path)
{
    if (!m_menuEndpoints.contains(surface))
        connect(surface, &QObject::destroyed, this,
                [this, surface] { m_menuEndpoints.remove(surface); });
    m_menuEndpoints[surface] = {std::move(service), std::move(path)};
    synchronize();
}
int NativeManager::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_windows.size());
}
QVariant NativeManager::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_windows.size() ||
        role != Qt::UserRole + 1)
        return {};
    return QVariant::fromValue(static_cast<QObject *>(m_windows[index.row()]));
}
QHash<int, QByteArray> NativeManager::roleNames() const
{
    return {{Qt::UserRole + 1, "record"}};
}
QString NativeManager::activeApplication() const
{
    return m_state.active.application
               ? m_applicationNames.value(m_state.active.application->value, "Application")
               : "Finder";
}
QVariantMap NativeManager::applicationMenuEntry(ApplicationId id, const QVariantList &workspaces,
                                               bool shown, bool active) const
{
    const auto appKey = m_applicationIds.key(id);
    return {{"id", qulonglong(id.value)},
            // The Application Switcher's saved order: an app ID lasts, a client's doesn't.
            {"orderKey", appKey.isEmpty() || appKey.startsWith("client:")
                ? QString("transient:%1").arg(id.value) : "app:" + appKey},
            {"name", m_applicationNames.value(id.value)},
            {"icon", applicationIcon(appKey)},
            {"hidden", m_state.applications.at(id).hidden},
            {"active", active},
            {"attention", m_wantsAttention.contains(id.value)},
            {"agent", m_authenticationApplications.contains(id.value)},
            {"workspaces", workspaces},
            {"onShownWorkspace", shown}};
}
QVariantList NativeManager::applications() const
{
    QVariantList result;
    for (auto id : m_state.applications_back_to_front)
    {
        // Where its windows are (Lily Hewitt, 2026-11-14): the workspace numbers in order, and
        // whether one shows, so the Application menu and switcher can say "Steam (2)".
        std::set<std::uint32_t> numbers;
        bool shown = false;
        for (const auto window : m_state.applications.at(id).windows_back_to_front)
            if (!m_state.windows.at(window).parent)
            {
                numbers.insert(m_state.windows.at(window).workspace);
                shown = shown || on_shown_workspace(m_state, window);
            }
        QVariantList workspaces;
        for (const auto number : numbers)
            workspaces.push_back(int(number));
        result.push_back(applicationMenuEntry(id, workspaces, shown, m_state.active.application == id));
    }
    return result;
}
void NativeManager::updateScreens(const DisplayLayout &layout)
{
    // The main display first; a mirrored session is one screen.
    std::vector<Screen> screens;
    for (const auto &output : layout.outputs())
    {
        const auto area = layout.mode() == DisplayLayout::Mode::Mirror ? layout.primaryRect() : output.logical;
        Screen screen{output.name.toStdString(), {{area.x(), area.y()},
                                                  {std::uint32_t(area.width()), std::uint32_t(area.height())}}};
        if (output.name == layout.primary())
            screens.insert(screens.begin(), std::move(screen));
        else if (layout.mode() == DisplayLayout::Mode::Extend)
            screens.push_back(std::move(screen));
    }
    if (!screens.empty() && screens.front().name == layout.primary().toStdString())
        dispatch(SetScreens{std::move(screens)});
}
std::size_t NativeManager::currentScreen() const
{
    if (m_state.active.window && m_state.windows.contains(*m_state.active.window))
        return window_screen(m_state, *m_state.active.window);
    const auto pointer = effectiveDisplayLayout().hostToDesktop(m_view->mapFromGlobal(QCursor::pos()).toPointF());
    if (m_state.screens.size() > 1)
        for (std::size_t i = 0; i < m_state.screens.size(); ++i)
            if (QString::fromStdString(m_state.screens[i].screen.name) == m_keyboardMonitor)
                return i;
    if (!pointer)
        return 0;
    return screen_of(m_state, {{int(pointer->x()), int(pointer->y())}, {1, 1}});
}
int NativeManager::shownWorkspace() const
{
    return int(m_state.screens.at(currentScreen()).workspace);
}
void NativeManager::showWorkspace(int workspace)
{
    if (shellModal() || workspace < 1 || workspace > int(workspace_count))
        return;
    if (m_state.move)
        finishWindowMove(m_state.move->window.value, false);
    dispatch(ShowWorkspace{std::uint32_t(currentScreen()), std::uint32_t(workspace)});
}
void NativeManager::moveWindowToWorkspace(int workspace)
{
    if (shellModal() || !m_state.active.window || workspace < 1 || workspace > int(workspace_count))
        return;
    if (m_state.move)
        finishWindowMove(m_state.move->window.value, false);
    dispatch(MoveToWorkspace{*m_state.active.window, std::uint32_t(workspace)});
}
QVariantMap NativeManager::screenWorkspaces() const
{
    QVariantMap result;
    for (const auto &screen : m_state.screens)
        result.insert(QString::fromStdString(screen.screen.name), int(screen.workspace));
    return result;
}
QString NativeManager::screenAt(const QRectF &rect) const
{
    const auto area = rect.toAlignedRect();
    const auto index = screen_of(m_state, {{area.x(), area.y()},
                                           {std::uint32_t(std::max(1, area.width())), std::uint32_t(std::max(1, area.height()))}});
    return QString::fromStdString(m_state.screens.at(index).screen.name);
}
void NativeManager::showWorkspaceOn(const QString &screen, int workspace)
{
    if (shellModal() || workspace < 1 || workspace > int(workspace_count))
        return;
    for (std::size_t index = 0; index < m_state.screens.size(); ++index)
        if (QString::fromStdString(m_state.screens[index].screen.name) == screen)
            dispatch(ShowWorkspace{std::uint32_t(index), std::uint32_t(workspace)});
}
// The desktop's own windows on `screen`: their workspace numbers and names.
static QMultiMap<int, QString> shellWorkspaces(const QVariantList &shellWindows, const QString &screen)
{
    QMultiMap<int, QString> result;
    for (const auto &value : shellWindows)
    {
        const auto window = value.toMap();
        const auto workspace = window.value("workspace").toInt();
        if (window.value("screen").toString() == screen && workspace >= 1 && workspace <= int(workspace_count))
            result.insert(workspace, window.value("name").toString());
    }
    return result;
}
void NativeManager::cycleWorkspace(int step, const QVariantList &shellWindows)
{
    if (shellModal())
        return;
    const auto screen = currentScreen();
    auto occupied = occupied_workspaces(m_state, screen);
    for (const auto workspace : shellWorkspaces(shellWindows, QString::fromStdString(m_state.screens.at(screen).screen.name)).keys())
        occupied.push_back(std::uint32_t(workspace));
    std::sort(occupied.begin(), occupied.end());
    occupied.erase(std::unique(occupied.begin(), occupied.end()), occupied.end());
    if (const auto next = next_workspace_among(m_state.screens.at(screen).workspace, occupied, step))
    {
        if (m_state.move)
            finishWindowMove(m_state.move->window.value, false);
        dispatch(ShowWorkspace{std::uint32_t(screen), *next});
    }
}
QVariantList NativeManager::workspaceMenu(const QVariantList &shellWindows) const
{
    const auto screen = currentScreen();
    const auto shell = shellWorkspaces(shellWindows, QString::fromStdString(m_state.screens.at(screen).screen.name));
    QVariantList result;
    for (std::uint32_t number = 1; number <= workspace_count; ++number)
    {
        // Each application once, in the order they were last used.
        QStringList names;
        for (auto it = m_state.applications_back_to_front.rbegin(); it != m_state.applications_back_to_front.rend(); ++it)
            for (const auto window : m_state.applications.at(*it).windows_back_to_front)
            {
                const auto &record = m_state.windows.at(window);
                if (!record.parent && record.workspace == number && window_screen(m_state, window) == screen)
                {
                    names.append(m_applicationNames.value(it->value, "Application"));
                    break;
                }
            }
        for (const auto &name : shell.values(int(number)))
            if (!name.isEmpty() && !names.contains(name))
                names.append(name);
        result.push_back(QVariantMap{{"number", number},
                                     {"shown", m_state.screens.at(screen).workspace == number},
                                     {"applications", names}});
    }
    return result;
}
void NativeManager::refreshApplicationIcons()
{
    m_applicationIconCache.clear();
    emit contextChanged();
}
QUrl NativeManager::applicationIcon(QString identity, int size) const
{
    if (identity.isEmpty() || identity.size() > 4096) return {};
    // QML reads this during construction. Discovery belongs to explicit catalog
    // refreshes; a getter must not start a scan before applications are installed.
    size = size == 32 ? 32 : 16;
    const auto cacheKey = identity + '/' + QString::number(size);
    if (const auto found = m_applicationIconCache.constFind(cacheKey); found != m_applicationIconCache.cend())
        return *found;
    // Only fixed classic identities may select private imported artwork. Modern apps retain
    // their own desktop-entry icon; no guessing an application from its displayed title.
    static const QMap<QString, QPair<QString, QString>> classic{
        {"org.frankenstein.Finder", {"finder", "system-file-manager"}},
        {"shell:control-panels-window", {"control-panels", "preferences-system"}},
        {"shell:control-panel", {"control-panel", "preferences-system"}},
        {"shell:calculator", {"calculator", "accessories-calculator"}},
        {"shell:key-caps", {"key-caps", "input-keyboard"}},
        {"shell:note-pad", {"note-pad", "accessories-text-editor"}},
        {"shell:scrapbook", {"scrapbook", "edit-paste"}},
        // The Apple menu's other items (Lily Hewitt 2026-11-09: it had no icons). Folders and each
        // control panel take an imported icon of that name when there is one, else the theme's.
        {"shell:folder", {"folder", "folder"}},
        {"shell:asset-importer", {"asset-importer", "document-import"}},
        {"shell:app-store", {"app-store", "system-software-install"}},
        {"shell:puzzle", {"puzzle", "applications-games"}},
        {"shell:snapshot", {"snapshot", "camera-photo"}},
        {"shell:sticky-notes", {"stickies", "knotes"}},
        {"shell:terminal", {"terminal", "utilities-terminal"}},
        {"shell:appearance", {"appearance", "preferences-desktop-theme"}},
        {"shell:bluetooth", {"bluetooth", "preferences-system-bluetooth"}},
        {"shell:date-time", {"date-time", "preferences-system-time"}},
        {"shell:desktop-picture", {"desktop-picture", "preferences-desktop-wallpaper"}},
        {"shell:energy", {"energy-saver", "preferences-system-power-management"}},
        {"shell:fingerprints", {"fingerprints", "preferences-desktop-user-password"}},
        {"shell:apple-menu-options", {"apple-menu-options", "preferences-desktop-menu"}},
        {"shell:extensions-manager", {"extensions-manager", "preferences-system-session-services"}},
        {"shell:file-exchange", {"file-exchange", "preferences-desktop-default-applications"}},
        {"shell:keyboard", {"keyboard", "input-keyboard"}},
        {"shell:launcher", {"launcher", "applications-other"}},
        {"shell:monitors", {"monitors", "preferences-desktop-display"}},
        {"shell:mouse", {"mouse", "input-mouse"}},
        {"shell:network", {"network", "preferences-system-network"}},
        {"shell:quick-controls", {"quick-controls", "preferences-system"}},
        {"shell:software-update", {"software-update", "system-software-update"}},
        {"shell:sound", {"sound", "preferences-desktop-sound"}},
        {"shell:startup-disk", {"startup-disk", "drive-harddisk"}},
        {"shell:speech", {"speech", "preferences-desktop-text-to-speech"}},
        {"shell:location-manager", {"location-manager", "preferences-system-network"}},
        {"shell:sherlock", {"sherlock", "system-search"}},
        {"shell:system-profiler", {"system-profiler", "computer"}}
    };
    // A control panel's own 9.2.2 icon, as the Asset Importer keeps it for the Control Panels window
    // (icons/control-panels/<panel>.png), comes before any other of that name.
    static const QMap<QString, QString> panels{
        {"shell:appearance", "appearance"}, {"shell:apple-menu-options", "apple-menu-options"},
        {"shell:control-strip-panel", "control-strip"}, {"shell:date-time", "date-time"}, {"shell:energy", "energy"},
        {"shell:extensions-manager", "extensions-manager"}, {"shell:file-exchange", "file-exchange"},
        {"shell:keyboard", "keyboard"}, {"shell:location-manager", "location-manager"}, {"shell:memory", "memory"},
        {"shell:monitors", "monitors"}, {"shell:mouse", "mouse"}, {"shell:network", "network"},
        {"shell:numbers", "numbers"}, {"shell:sound", "sound"}, {"shell:speech", "speech"},
        {"shell:startup-disk", "startup-disk"}, {"shell:text", "text"}};
    QImage image;
    const auto known = classic.constFind(identity);
    if (const auto panel = panels.constFind(identity); panel != panels.cend()) {
        const auto base = m_personalAssets + "/icons/control-panels/" + *panel;
        if (size == 16) image = IconStore::resolve(base + "-16.png", size);
        if (image.isNull()) image = IconStore::resolve(base + ".png", size);
    }
    if (image.isNull() && known != classic.cend()) {
        const auto base = m_personalAssets + "/icons/" + known->first;
        if (size == 16) image = IconStore::resolve(base + "-16.png", size);
        if (image.isNull()) image = IconStore::resolve(base + ".png", size);
    }
    if (image.isNull()) image = IconStore::resolve(m_catalog->applicationIcon(identity), size);
    if (image.isNull() && known != classic.cend()) image = IconStore::resolve(known->second, size);
    // Return an in-memory image: no extra provider/thread, disk cache, or copied personal asset.
    QUrl result;
    if (!image.isNull()) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        if (buffer.open(QIODevice::WriteOnly) && image.save(&buffer, "PNG"))
            result = QUrl("data:image/png;base64," + QString::fromLatin1(bytes.toBase64()));
    }
    if (m_applicationIconCache.size() >= 512) m_applicationIconCache.clear();
    m_applicationIconCache.insert(cacheKey, result);
    return result;
}
ManagedWindow *NativeManager::windowForSurface(QWaylandSurface *surface) const
{
    for (auto *window : m_windows)
        if (surface && window->xdg && window->xdg->surface() == surface)
            return window;
    return nullptr;
}
void NativeManager::attachShell(QWaylandXdgShell *shell)
{
    connect(shell, &QWaylandXdgShell::toplevelCreated, this, &NativeManager::createWindow);
    connect(shell, &QWaylandXdgShell::popupCreated, this,
            [](QWaylandXdgPopup *popup, QWaylandXdgSurface *) { ClientSurfaceItem::trackPopup(popup); });
}
void NativeManager::updateWindowRelationship(ManagedWindow *record)
{
    if (!record || !record->top || !m_state.windows.contains(record->identity)) return;
    std::optional<WindowId> parent;
    for (auto *candidate : m_windows)
        if (candidate->top == record->top->parentToplevel()) parent = candidate->identity;
    dispatch(SetWindowRelationship{record->identity, parent, record->modal()});
    dispatch(SetShadeEligibility{record->identity, record->serverDecorated()});
    emit record->changed();
}
static QString launchDisplayKey(const QString &appId)
{
    const QString id = appId.trimmed();
    // GLFW uses Minecraft's startup title as its X11 class, including the game version.
    static const QRegularExpression minecraft(
        R"(^Minecraft\*?(?: [0-9].*)?$)", QRegularExpression::CaseInsensitiveOption);
    return minecraft.match(id).hasMatch() ? QStringLiteral("minecraft") : id;
}
QRect NativeManager::preferredLaunchDisplay(const QString &appId) const
{
    const auto rule = m_launchDisplayRules.value(launchDisplayKey(appId)).toObject();
    const auto name = rule.value("output").toString();
    if (name.isEmpty())
        return {};
    const auto layout = effectiveDisplayLayout();
    if (layout.mode() == DisplayLayout::Mode::Mirror)
        return {};
    const auto *output = layout.matchingOutput({name, {}, 1, "normal", rule.value("edid").toString()});
    return output ? output->logical : QRect{};
}
void NativeManager::createWindow(QWaylandXdgToplevel *top, QWaylandXdgSurface *xdg)
{
    if (!top || !xdg || !liveSurfaceClientPid(xdg->surface()))
        return;
    if (m_dropProcess && liveSurfaceClientPid(xdg->surface()) == m_dropProcess->processId() &&
        executableIs(m_dropProcess->processId(), "frankenstein-drop-receiver"))
    {
        m_dropSurface = xdg->surface();
        top->sendConfigure(QSize(2, 2), QList<QWaylandXdgToplevel::State>{});
        queueClientFlush();
        return; // Protocol endpoint only; never a focusable desktop window.
    }
    // Initial configure is required before the first mapped buffer.
    top->sendConfigure(QSize(0, 0), QList<QWaylandXdgToplevel::State>{});
    auto mapped = std::make_shared<QPointer<ManagedWindow>>();
    // Requests can precede the first buffer, including when Qt recreates a
    // toplevel after a display change. Observe intent at protocol creation,
    // rather than connecting only after the window has mapped.
    auto requestedFullscreen=std::make_shared<bool>(false);
    auto requestedOutput=std::make_shared<QPointer<QWaylandOutput>>();
    const auto applyFullscreenIntent=[this,safeTop=QPointer(top),mapped,requestedFullscreen,requestedOutput] {
        if(!safeTop) return;
        // Qt's shell-item integration also answers fullscreen with the entire
        // render-window size. Reconcile after its synchronous signal handlers
        // so our monitor policy is the final configure, not a canvas-sized one.
        if(*mapped) setFullScreen(mapped->data(),*requestedFullscreen,requestedOutput->data());
        else {
            const auto states=*requestedFullscreen
                ? QList<QWaylandXdgToplevel::State>{QWaylandXdgToplevel::FullscreenState}
                : QList<QWaylandXdgToplevel::State>{};
            auto target = safeTop->parentToplevel() ? QRect{} : preferredLaunchDisplay(safeTop->appId());
            if (target.isEmpty())
                target = requestedScreen(requestedOutput->data());
            safeTop->sendConfigure(*requestedFullscreen?(target.isEmpty()?primaryDisplayRect():target).size():QSize(0,0),states);
            queueClientFlush();
        }
    };
    // Qt's shell-item handlers for full screen and maximize, connected after ours, ignore any
    // named output and dereference the item's view output. That is empty while reconcileSurfaces
    // finds no monitor for the view: in Extend before the client bound wl_output, and while the
    // window is hidden or has no buffer. Full screen crashed the whole desktop that way, also for
    // X11 games through xwayland-satellite, which name a monitor (2026-11-14). Give such views the
    // named monitor, else the window's own (so even Qt's interim configure has the right size).
    const auto giveViewsAMonitor=[this,mapped,surface=QPointer(xdg->surface())](QWaylandOutput *named) {
        if(!surface) return;
        auto *fallback=named && !named->property("platinumRetired").toBool() ? named
                       : *mapped ? outputForScreen(windowScreen(mapped->data()))
                       : m_compositor ? m_compositor->defaultOutput() : nullptr;
        for(auto *view:surface->views())
            if(!view->output() && fallback) view->setOutput(fallback);
    };
    connect(top,&QWaylandXdgToplevel::setFullscreen,this,
            [this,requestedFullscreen,requestedOutput,applyFullscreenIntent,giveViewsAMonitor](QWaylandOutput *output) {
                *requestedFullscreen=true;
                *requestedOutput=output;
                giveViewsAMonitor(output); // Our policy below still sends the final configure.
                QTimer::singleShot(0,this,applyFullscreenIntent);
            });
    connect(top,&QWaylandXdgToplevel::setMaximized,this,[giveViewsAMonitor] { giveViewsAMonitor(nullptr); });
    connect(top,&QWaylandXdgToplevel::unsetFullscreen,this,
            [this,requestedFullscreen,applyFullscreenIntent] {
                *requestedFullscreen=false;
                QTimer::singleShot(0,this,applyFullscreenIntent);
            });
    connect(
        xdg->surface(), &QWaylandSurface::hasContentChanged, this,
        [this, safeTop = QPointer(top), safeXdg = QPointer(xdg), mapped,requestedFullscreen,requestedOutput]
        {
            if (!safeTop || !safeXdg)
                return;
            auto *surface=safeXdg->surface();
            if(surface && *mapped && liveSurfaceClientPid(surface) && !surface->hasContent() &&
               surface->property("platinumCommittedNullBuffer").isValid() &&
               !surface->property("platinumCommittedNullBuffer").toBool()) {
                // Qt6.12's ClientBuffer::hasContent tests the wl_buffer handle,
                // even for a destroyed committed SHM buffer.
                // A resize can destroy that handle, then commit only state and
                // wait for a frame before replacing it. This is not attach(NULL)
                // (observed separately at protocol commit). Keep window/intent and finish
                // its callback instead of unmapping it into a repaint deadlock.
                surface->sendFrameCallbacks();
                queueClientFlush();
                return;
            }
            if (!safeXdg->surface() || !liveSurfaceClientPid(safeXdg->surface()) ||
                !safeXdg->surface()->hasContent())
            {
                if (*mapped)
                    retireWindow(mapped->data());
                mapped->clear();
                *requestedFullscreen=false;
                return;
            }
            if (*mapped)
                return;
            auto *top = safeTop.data();
            auto *xdg = safeXdg.data();
            std::optional<WindowId> parent;
            for (auto *existing : m_windows)
                if (existing->top == top->parentToplevel())
                    parent = existing->identity;
            const QString key = top->appId().isEmpty()
                                    ? QString("client:%1").arg(liveSurfaceClientPid(xdg->surface()))
                                    : top->appId();
            if (!parent && !m_applicationIds.contains(key))
            {
                auto id = ApplicationId{++m_nextApp};
                m_applicationIds.insert(key, id);
                m_applicationNames[id.value] = applicationDisplayName(key, top->title());
                dispatch(RegisterApplication{id});
            }
            auto application =
                parent ? m_state.windows.at(*parent).application : m_applicationIds.value(key);
            auto *client = xdg->surface()->client();
            if (!m_clientApplications.contains(client))
                connect(client, &QObject::destroyed, this,
                        [this, client] { forgetClient(client); });
            m_clientApplications[client].insert(application.value);
            auto *record = new ManagedWindow(this);
            *mapped = record;
            record->clientIdentity = client;
            record->viaX11Bridge = m_x11 && m_x11->ownsWaylandPeer(liveSurfaceClientPid(xdg->surface()));
            record->identity = {++m_nextWindow};
            record->top = top;
            record->xdg = xdg;
            // Every Firefox gets the Platinum frame. With normal application settings (Lily Hewitt,
            // 2026-10-20) their own profile otherwise drew its own title bar: no Platinum title
            // bar or resize box, and its shadow moved the window when focus changed.
            record->classicBrowserFrame = firefoxClient(liveSurfaceClientPid(xdg->surface()));
            record->authentication = authenticationAgentClient(liveSurfaceClientPid(xdg->surface()));
            // The password box's agent keeps running between boxes; it is left out of the
            // application menu and Command-Tab (still an ordinary process, as in btop).
            if (record->authentication && !parent && !m_authenticationApplications.contains(application.value))
            {
                m_authenticationApplications.insert(application.value);
                emit contextChanged();
            }
            QSize size = xdg->windowGeometry().size();
            if (size.isEmpty())
                size = xdg->surface()->destinationSize();
            if (size.isEmpty())
                size = QSize(640, 430);
            const auto preferred = top->parentToplevel() ? QRect{} : preferredLaunchDisplay(top->appId());
            const auto initialScreen = preferred.isEmpty() ? primaryDisplayRect() : preferred;
            const int cascade = int((m_nextWindow - 1) % 7);
            QPoint initialPosition = initialScreen.topLeft() + QPoint(80 + cascade * 30, 65 + cascade * 28);
            if (!preferred.isEmpty())
                initialPosition = DisplayLayout::reachablePositionOn(preferred, initialPosition, size, true);
            record->geometry = {{initialPosition.x(), initialPosition.y()},
                                {uint(size.width()), uint(size.height())}};
            // A tab dragged out of its browser opens where it was let go, on whichever display
            // that was, with the pointer over its tab strip (Lily Hewitt, 2026-11-12).
            if (!parent && m_tabDetach.pid && m_tabDetach.since.isValid() && m_tabDetach.since.elapsed() < 3000 &&
                liveSurfaceClientPid(xdg->surface()) == m_tabDetach.pid)
            {
                const auto position = effectiveDisplayLayout().reachablePosition(
                    {m_tabDetach.at.x() - 80, m_tabDetach.at.y() - 12}, size, true);
                record->geometry.position = {position.x(), position.y()};
                m_tabDetach = {};
            }
            if (parent && record->modal())
            {
                const auto &owner = m_state.windows.at(*parent).geometry;
                const auto position=effectiveDisplayLayout().reachablePosition(
                    {owner.position.x+(int(owner.observed_size.width)-size.width())/2,
                     owner.position.y+(int(owner.observed_size.height)-size.height())/2},size,true);
                record->geometry.position={position.x(),position.y()};
            }
            beginInsertRows({}, int(m_windows.size()), int(m_windows.size()));
            m_windows.push_back(record);
            endInsertRows();
            m_interfaceSounds->play("wopn");
            const bool canShade = record->serverDecorated();
            dispatch(RegisterWindow{record->identity, application, record->geometry, canShade,
                                    parent, record->modal()});
            if (!shellModal())
                dispatch(ActivateWindow{record->identity});
            connect(top, &QWaylandXdgToplevel::startMove, record,
                    [this, record](QWaylandSeat *seat)
                    {
                        // A client-side title bar requests the same compositor grab as our
                        // own chrome. Require an actual pointer press on that client's surface.
                        if (!m_compositor || seat != m_compositor->defaultSeat() || !seat->pointer() ||
                            !seat->pointer()->isButtonPressed() || !seat->mouseFocus() ||
                            seat->mouseFocus()->surface() != record->xdg->surface())
                            return;
                        beginWindowMove(record->id(), seat->pointer()->currentSpacePosition());
                        if (m_state.move && m_state.move->window == record->identity)
                        {
                            ++m_clientMoveGeneration;
                            m_clientMoveWindow = record->id();
                        }
                    });
            connect(top, &QWaylandXdgToplevel::titleChanged, record,
                    [this, record, key, application, root = !parent.has_value()]
                    {
                        if (root && m_applicationNames.contains(application.value))
                            m_applicationNames[application.value] = applicationDisplayName(key, record->title());
                        emit record->changed();
                        synchronize();
                    });
            connect(xdg, &QWaylandXdgSurface::windowGeometryChanged, record,
                    [this, record]
                    {
                        if (!record->xdg)
                            return;
                        auto size = record->xdg->windowGeometry().size();
                        if (size.width() > 0 && size.height() > 0)
                            dispatch(ObserveContentSize{record->identity,
                                                        {uint(size.width()), uint(size.height())}});
                        emit record->changed(); // contentOffset
                    });
            connect(top,&QWaylandXdgToplevel::fullscreenChanged,record,[this,record] {
                // Qt's integration restores its saved moveItem position on the
                // normal-state acknowledgement. Apply unplug recovery after it.
                QTimer::singleShot(0,record,[this,record]{rescueRestoredWindow(record);});
            });
            connect(xdg->surface(), &QWaylandSurface::surfaceDestroyed, record,
                    [this, record] { retireWindow(record); });
            connect(top, &QWaylandXdgToplevel::setMinimized, record,
                    [this, record]
                    {
                        auto it = m_state.windows.find(record->identity);
                        if (it != m_state.windows.end())
                            dispatch(HideApplication{it->second.application});
                    });
            connect(top, &QWaylandXdgToplevel::setMaximized, record,
                    [this, record] { zoom(record->id()); });
            connect(top, &QWaylandXdgToplevel::unsetMaximized, record,
                    [this, record]
                    {
                        if (record->zoomed)
                            zoom(record->id());
                    });
            auto relationship = [this, record]
            {
                updateWindowRelationship(record);
            };
            connect(top, &QWaylandXdgToplevel::parentToplevelChanged, record, relationship);
            connect(top, &QWaylandXdgToplevel::modalChanged, record, relationship);
            connect(top, &QWaylandXdgToplevel::minSizeChanged, record, &ManagedWindow::changed);
            connect(top, &QWaylandXdgToplevel::maxSizeChanged, record, &ManagedWindow::changed);
            // A client fixing its size too big for the screen goes full screen (oversizedFixedWindow).
            const auto fitOversized = [this, record]
            {
                if (!record->fullScreen && oversizedFixedWindow(record))
                    setFullScreen(record, true, nullptr);
            };
            connect(top, &QWaylandXdgToplevel::minSizeChanged, record, fitOversized);
            connect(top, &QWaylandXdgToplevel::maxSizeChanged, record, fitOversized);
            fitOversized();
            connect(top, &QWaylandXdgToplevel::decorationModeChanged, record,
                    [this, record]
                    {
                        if (record->top)
                            dispatch(
                                SetShadeEligibility{record->identity, record->serverDecorated()});
                        emit record->changed(); // A modal's shade policy may stay unchanged.
                    });
            if (*requestedFullscreen)
            {
                if (!preferred.isEmpty())
                    *requestedOutput = outputForScreen(preferred);
                setFullScreen(record, true, requestedOutput->data());
            }
            const auto id = record->id();
            QTimer::singleShot(0, this,
                               [this, id, preferred]
                               {
                                   if (auto *record=find(id); record && record->top && !record->fullScreen) {
                                       const QSize size(record->width(),record->height());
                                       const bool onPreferred = preferred.contains(record->x(), record->y())
                                           && preferred == preferredLaunchDisplay(record->top->appId());
                                       const auto screen = onPreferred ? preferred : windowScreen(record);
                                       const auto fit=boundedContentSize(size.boundedTo(QSize(screen.width()-12,screen.height()-60)),
                                                                        record->top->minSize(),record->top->maxSize());
                                       if (fit!=size) resizeWindow(id,fit.width(),fit.height());
                                       const QPoint current(record->x(), record->y());
                                       const auto position = onPreferred
                                           ? DisplayLayout::reachablePositionOn(preferred, current, fit, true)
                                           : effectiveDisplayLayout().reachablePosition(current, fit, true);
                                       moveWindow(id,position.x(),position.y());
                                   }
                                   if (find(id) && !shellModal() &&
                                       desired_focus(m_state).window == WindowId{id})
                                       emit focusWindow(id);
                               });
        });
}
void NativeManager::retireWindow(ManagedWindow *record)
{
    auto row = m_windows.indexOf(record);
    if (row < 0)
        return;
    {
        QScopedValueRollback<bool> defer(m_synchronizationDeferred, true);
        std::optional<ApplicationId> application;
        if (const auto found = m_state.windows.find(record->identity); found != m_state.windows.end())
        {
            application = found->second.application;
            dispatch(RemoveWindow{record->identity});
        }
        if (record->top)
            disconnect(record->top, nullptr, record, nullptr);
        if (record->xdg)
        {
            disconnect(record->xdg, nullptr, record, nullptr);
            disconnect(record->xdg->surface(), nullptr, record, nullptr);
        }
        beginRemoveRows({}, row, row);
        m_windows.removeAt(row);
        endRemoveRows();
        m_interfaceSounds->play("wcls");
        if (record->viaX11Bridge && application)
        {
            // Unrelated X11 applications share the bridge's one long-lived
            // Wayland connection. It is not evidence that a closed game is
            // still running. Keep its claim only while it has mapped windows.
            const bool anotherWindow = std::any_of(m_windows.cbegin(), m_windows.cend(), [&](auto *other) {
                const auto found = m_state.windows.find(other->identity);
                return other->clientIdentity == record->clientIdentity && found != m_state.windows.end() &&
                       found->second.application == *application;
            });
            if (!anotherWindow)
            {
                auto claims = m_clientApplications.find(record->clientIdentity);
                if (claims != m_clientApplications.end()) claims->remove(application->value);
                removeUnclaimedApplication(*application);
            }
        }
        record->deleteLater();
    }
    synchronize();
}
QString NativeManager::applicationDisplayName(const QString &key, const QString &title) const
{
    const auto catalogName = m_catalog->applicationName(key);
    if (!catalogName.isEmpty()) return catalogName;
    static const QRegularExpression steam("^steam_app_[0-9]+$");
    if (steam.match(key).hasMatch())
    {
        auto label = title.left(1024);
        for (auto &character : label)
            if (!character.isPrint()) character = QChar(' ');
        label = label.simplified().left(120);
        if (!label.isEmpty() && label != key) return label;
    }
    return key.section('.', -1);
}
void NativeManager::removeUnclaimedApplication(ApplicationId application)
{
    if (application == m_desktopApplication) return;
    const auto found = m_state.applications.find(application);
    if (found != m_state.applications.end() && !found->second.windows_back_to_front.empty()) return;
    for (const auto &claims : m_clientApplications)
        if (claims.contains(application.value)) return;
    if (found != m_state.applications.end()) dispatch(RemoveApplication{application});
    m_applicationNames.remove(application.value);
    for (auto it = m_applicationIds.begin(); it != m_applicationIds.end();)
        if (it.value() == application) it = m_applicationIds.erase(it);
        else ++it;
}
void NativeManager::forgetClient(QWaylandClient *client)
{
    {
        // Remove every window belonging to this connection before applying focus,
        // menu or configure effects. Intermediate policy states can otherwise pick
        // another window whose surface has already lost this same client.
        QScopedValueRollback<bool> defer(m_synchronizationDeferred, true);
        const auto candidates = m_clientApplications.take(client);
        for (auto *record : QList(m_windows))
            if (record->clientIdentity == client)
                retireWindow(record);
        for (auto id : candidates)
            removeUnclaimedApplication({id});
    }
    synchronize();
}
ManagedWindow *NativeManager::find(qulonglong id) const
{
    for (auto *window : m_windows)
        if (window->id() == id)
            return window;
    return nullptr;
}
void NativeManager::dispatch(Event event)
{
    auto result = transition(m_state, {m_state.session, std::move(event)});
    if (result.status == Status::rejected)
    {
        qWarning("Policy rejected event: %d", int(result.rejection));
        return;
    }
    if (result.status == Status::no_change)
        return;
    const bool moveChanged = m_state.move != result.next.move;
    const bool previewOnly = result.effects.size() == 1 &&
                            std::holds_alternative<PublishMoveOutline>(result.effects.front());
    m_state = std::move(result.next);
    if (moveChanged && !m_state.move && m_moveSnapshot)
    {
        m_moveSnapshot->image = {};
        m_movePreviewVisible = false;
    }
    if (moveChanged)
        emit windowMoveChanged();
    // Preview motion never changes a client, focus, stacking, menus or persisted placement.
    if (previewOnly)
        return;
    synchronize();
}
void NativeManager::synchronize()
{
    if (m_synchronizationDeferred)
        return;
    // QML animation callbacks can update the input barrier while evaluating a
    // record notification. The outer reconciliation consumes that updated state;
    // nested notifications would re-enter the same collapsed-property binding.
    QScopedValueRollback<bool> reconciling(m_synchronizationDeferred, true);
    const auto order = visible_order(m_state);
    m_authenticationLayer = 0;
    m_authenticationApplication = 0;
    for (auto *record : m_windows)
    {
        auto it = m_state.windows.find(record->identity);
        if (it == m_state.windows.end())
            continue;
        record->geometry = it->second.geometry;
        record->shaded = it->second.collapsed;
        // Hidden with its application, or waiting on a workspace that isn't showing.
        record->visible = presentation(m_state, record->identity) != Presentation::hidden;
        record->shadeAllowed = it->second.shade_eligible;
        record->selected = m_state.active.window == record->identity;
        if (record->popUpWindow)
        {
            record->popUpShown = record->selected;
            if (record->popUpShown && popUpPosition(record) != QPoint(record->x(), record->y()))
                QTimer::singleShot(0, this, [this, id = record->id()] { placePopUp(find(id)); });
        }
        if (record->top && liveSurfaceClientPid(record->xdg ? record->xdg->surface() : nullptr) &&
            record->configuredActive != record->selected)
        {
            record->configuredActive = record->selected;
            record->top->sendConfigure(record->fullScreen ? record->fullScreenGeometry.size()
                                                          : QSize(record->width(), record->height()),
                                       configureStates(record));
        }
        auto layer = std::find(order.begin(), order.end(), record->identity);
        record->z = layer == order.end() ? 0 : int(layer - order.begin()) + 1;
        if (record->authentication && record->visible && record->z > m_authenticationLayer)
        {
            m_authenticationLayer = record->z;
            m_authenticationApplication = it->second.application.value;
        }
        emit record->changed();
    }
    // An application that comes forward no longer asks for attention; nor does one that quit.
    if (m_state.active.application)
        m_wantsAttention.remove(m_state.active.application->value);
    for (auto it = m_wantsAttention.begin(); it != m_wantsAttention.end();)
        it = m_state.applications.contains(ApplicationId{*it}) ? std::next(it) : m_wantsAttention.erase(it);
    // A password box sounds the alert as it appears, as a 9.2.2 alert does (Lily Hewitt, 2026-11-12:
    // the Mac bing on the password box): the alert sound chosen in the Sound control panel, her own
    // 9.2.2 sounds when imported. Once per box, not on every change while it shows.
    const bool passwordBox = m_authenticationLayer > 0;
    if (passwordBox && !m_passwordBoxShowing)
        if (auto *sounds = qobject_cast<AlertSounds *>(m_alertSounds))
            sounds->play();
    m_passwordBoxShowing = passwordBox;
    auto *active = m_state.active.window ? find(m_state.active.window->value) : nullptr;
    selectMenuProvider(m_broker, active);
    updateMonitorContexts();
    emit contextChanged();
    auto focus = desired_focus(m_state);
    auto *window = !shellModal() && focus.window ? find(focus.window->value) : nullptr;
    if (window && (window->shadeInMotion ||
                   !liveSurfaceClientPid(window->xdg ? window->xdg->surface() : nullptr)))
        window = nullptr;
    if (m_compositor)
        m_compositor->defaultSeat()->setKeyboardFocus(window && window->xdg ? window->xdg->surface()
                                                                            : nullptr);
    if (window)
        emit focusWindow(window->id());
    else if (desktopActive() && !m_state.menu && !shellModal())
        emit focusDesktop();
    queueClientFlush();
    if (!m_stateFile.isEmpty())
    {
        QSaveFile file(m_stateFile);
        if (file.open(QIODevice::WriteOnly))
        {
            file.write(QJsonDocument::fromVariant(snapshot()).toJson());
            file.commit();
        }
    }
}
void NativeManager::queueClientFlush()
{
    if (!m_compositor || m_flushQueued)
        return;
    m_flushQueued = true;
    QTimer::singleShot(0, this,
                       [this]
                       {
                           m_flushQueued = false;
                           // Qt normally flushes before its event loop blocks. Polling/nested
                           // event loops can keep running without that signal. Flush outgoing
                           // requests after this turn; do not reenter Wayland request dispatch.
                           wl_display_flush_clients(m_compositor->display());
                       });
}
void NativeManager::activate(qulonglong id, bool expand)
{
    if (shellModal())
        return;
    // Already in front, the state doesn't change and nothing would give its client the keyboard
    // back if a desktop window had taken it: a click on the window always does.
    const bool already = m_state.active.window && m_state.active.window->value == id;
    dispatch(ActivateWindow{{id}, expand ? Expansion::restore : Expansion::preserve});
    if (already)
        refocus();
}
void NativeManager::refocus()
{
    const auto focus = desired_focus(m_state);
    auto *window = !shellModal() && focus.window ? find(focus.window->value) : nullptr;
    if (window)
        emit focusWindow(window->id());
    else
        emit focusDesktop();
}
void NativeManager::contextClickWindow(qulonglong id, QPointF point)
{
    if (!m_compositor || shellModal() || menuOpen() || m_nativeDragging)
        return;
    activate(id);
    auto *window = find(id);
    if (!window || !window->active() || window->collapsed() || window->shadeInMotion)
        return;
    auto *client = qobject_cast<QWaylandQuickItem *>(
        visualChild(m_view->rootObject(), "client-" + QString::number(id)));
    if (!client || !client->contains(client->mapFromScene(point)))
        return;
    auto *seat = m_compositor->defaultSeat();
    seat->sendMouseMoveEvent(client->view(), client->mapToSurface(client->mapFromScene(point)),
                             point);
    seat->sendMousePressEvent(Qt::RightButton);
    seat->sendMouseReleaseEvent(Qt::RightButton);
    queueClientFlush();
}
void NativeManager::activateApplication(qulonglong id)
{
    if (shellModal())
        return;
    dispatch(ActivateApplication{{id}});
}
void NativeManager::shade(qulonglong id)
{
    if (shellModal())
        return;
    auto it = m_state.windows.find({id});
    if (it != m_state.windows.end())
    {
        m_interfaceSounds->play(it->second.collapsed ? "wexp" : "wcol");
        dispatch(SetCollapsed{{id}, !it->second.collapsed});
    }
}
void NativeManager::setShadeInMotion(qulonglong id, bool running)
{
    auto *window = find(id);
    if (!window || window->shadeInMotion == running)
        return;
    window->shadeInMotion = running;
    synchronize();
    // A right-click on a shaded window rolls it down first; fill the screen once it has.
    if (!running && window->fillPending)
    {
        window->fillPending = false;
        fillScreen(id);
    }
}
// The frame around a pop-up's content: 3 px each side, the 20 px tab and its 3 px edge above
// (where a title bar would be), the 13 px grip strip, and 4 px below.
QPoint NativeManager::popUpPosition(const ManagedWindow *w) const
{
    const auto screen = w->popUpArea;
    const int top = screen.y() + platinumMenuBarHeight;
    const int x = std::clamp(w->tabX, screen.x(), std::max(screen.x(), screen.right() + 1 - (w->width() + 6)));
    return {x, std::max(top, screen.bottom() + 1 - (w->height() + 27 + 13))};
}
void NativeManager::placePopUp(ManagedWindow *w)
{
    if (!w || !w->popUpWindow || shellModal())
        return;
    const auto at = popUpPosition(w);
    if (at != QPoint(w->x(), w->y()))
        dispatch(SetPosition{w->identity, {at.x(), at.y()}});
}
bool NativeManager::setPopUp(qulonglong id, bool popUp)
{
    auto *w = find(id);
    if (!w || shellModal() || w->shadeInMotion || (popUp && !w->canPopUp()))
        return false;
    if (w->popUpWindow == popUp)
        return true;
    if (w->collapsed())
        dispatch(SetCollapsed{{id}, false});
    w->popUpWindow = popUp;
    w->popUpShown = false;
    if (popUp)
    {
        w->popUpArea = windowScreen(w);
        w->tabX = w->x();
    }
    emit w->changed();
    // It opens where it is: active, standing on the bottom of its screen.
    activate(id);
    if (popUp)
        placePopUp(w);
    else
        moveWindow(id, w->x(), w->y());
    synchronize();
    return true;
}
void NativeManager::togglePopUp(qulonglong id)
{
    auto *w = find(id);
    if (!w || !w->popUpWindow || shellModal())
        return;
    if (w->popUpShown)
    {
        activateDesktop();
        return;
    }
    activate(id);
    placePopUp(w);
}
bool NativeManager::dropAtScreenBottom(qulonglong id, QPointF pointer)
{
    auto *w = find(id);
    if (!w || !w->canPopUp() || w->popUpWindow)
        return false;
    const auto screen = effectiveDisplayLayout().screenForWindow(QRect(pointer.toPoint(), QSize(1, 1)));
    if (!screen.contains(pointer.toPoint()) || pointer.y() < screen.bottom() - 2)
        return false;
    return setPopUp(id, true);
}
void NativeManager::movePopUpTab(qulonglong id, int x)
{
    auto *w = find(id);
    if (!w || !w->popUpWindow || shellModal())
        return;
    const auto screen = w->popUpArea;
    w->tabX = std::clamp(x, screen.x(), std::max(screen.x(), screen.right() + 1 - 40));
    emit w->changed();
    if (w->popUpShown)
        placePopUp(w);
}
void NativeManager::releasePopUp(qulonglong id, int x, int y)
{
    auto *w = find(id);
    if (!w || !w->popUpWindow || !setPopUp(id, false))
        return;
    moveWindow(id, x, y);
}
void NativeManager::resizePopUp(qulonglong id, int x, int width, int height)
{
    auto *w = find(id);
    if (!w || !w->popUpShown)
        return;
    w->tabX = x;
    resizeWindow(id, width, height);
    placePopUp(w);
}
bool NativeManager::popUpForSurface(uint pid, uint surfaceId, int request)
{
    for (auto *w : m_windows)
    {
        auto *surface = w->xdg ? w->xdg->surface() : nullptr;
        if (!surface || !surface->resource() || wl_resource_get_id(surface->resource()) != surfaceId ||
            liveSurfaceClientPid(surface) != qint64(pid))
            continue;
        return request < 0 ? w->popUpWindow : setPopUp(w->id(), request > 0);
    }
    return false;
}
QVariantList NativeManager::displayOutputs() const
{
    const auto layout = effectiveDisplayLayout();
    QVariantList result;
    static const QStringList internalPrefixes{"eDP", "LVDS", "DSI"};
    for (const auto &output : layout.outputs())
    {
        const bool internal = std::any_of(internalPrefixes.cbegin(), internalPrefixes.cend(),
                                          [&](const QString &prefix) { return output.name.startsWith(prefix); });
        result.append(QVariantMap{{"name", output.name},
                                  {"label", m_displayDetails.labels.value(output.name, output.name)},
                                  {"modes", m_displayDetails.modes.value(output.name).toMap().value("modes")},
                                  {"mode", m_displayDetails.modes.value(output.name).toMap().value("mode")},
                                  {"x", output.logical.x()},
                                  {"y", output.logical.y()},
                                  {"width", output.logical.width()},
                                  {"height", output.logical.height()},
                                  {"scale", output.scale},
                                  {"transform", output.transform},
                                  {"primary", output.name == layout.primary()},
                                  {"internal", internal}});
    }
    return result;
}
QVariantList NativeManager::launchDisplayOptions(qulonglong id) const
{
    const auto *window = find(id);
    if (!window || !window->top || window->top->parentToplevel() || window->authentication)
        return {};
    const auto key = launchDisplayKey(window->top->appId());
    if (key.isEmpty())
        return {};
    const auto layout = effectiveDisplayLayout();
    const bool hasRule = m_launchDisplayRules.contains(key);
    const auto preferred = preferredLaunchDisplay(window->top->appId());
    QVariantList options{QVariantMap{{"name", QString{}}, {"label", "System Default"},
                                     {"selected", !hasRule}, {"enabled", true}}};
    for (const auto &output : layout.outputs())
    {
        auto label = m_displayDetails.labels.value(output.name, output.name).toString();
        if (label != output.name)
            label += " (" + output.name + ')';
        options.append(QVariantMap{{"name", output.name}, {"label", label},
                                   {"selected", preferred == output.logical},
                                   {"enabled", layout.mode() == DisplayLayout::Mode::Extend}});
    }
    if (hasRule && preferred.isEmpty())
        options.append(QVariantMap{{"label", "Saved display unavailable"}, {"selected", true},
                                   {"enabled", false}});
    return options;
}
bool NativeManager::setLaunchDisplay(qulonglong id, const QString &name)
{
    const auto *window = find(id);
    if (!window || !window->top || window->top->parentToplevel() || window->authentication)
        return false;
    const auto key = launchDisplayKey(window->top->appId());
    if (key.isEmpty())
        return false;

    auto rules = m_launchDisplayRules;
    if (name.isEmpty())
        rules.remove(key);
    else
    {
        const auto layout = effectiveDisplayLayout();
        const auto &outputs = layout.outputs();
        const auto output = std::find_if(outputs.cbegin(), outputs.cend(), [&](const DisplayOutput &d)
                                        { return d.name == name; });
        if (layout.mode() != DisplayLayout::Mode::Extend || output == outputs.cend())
            return false;
        rules.insert(key, QJsonObject{{"output", output->name}, {"edid", output->edid}});
    }
    if (rules == m_launchDisplayRules)
        return true;

    const auto data = QJsonDocument(rules).toJson();
    QSaveFile file(m_profile + "/application-displays.json");
    if (data.size() > 64 * 1024 || QFileInfo(file.fileName()).isSymLink() ||
        !file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
    {
        emit errorOccurred("The application’s launch display could not be saved.");
        return false;
    }
    m_launchDisplayRules = std::move(rules);
    return true;
}
bool NativeManager::displayArrangementAvailable() const
{
    return m_displayLayout.has_value() && m_sessionControl && m_sessionControl->available();
}
bool NativeManager::setUseAllDisplays(bool all)
{
    // Keep the supervisor's other choices (the monitors switched off) in the same file.
    QJsonObject settings;
    {
        QFile current(m_profile + "/displays.json");
        if (!QFileInfo(current.fileName()).isSymLink() && current.open(QIODevice::ReadOnly) && current.size() <= 16384)
            settings = QJsonDocument::fromJson(current.readAll()).object();
    }
    if (!settings.contains("version"))
        settings.insert("version", 1);
    settings.insert("mode", all ? "extend" : "single");
    QSaveFile file(m_profile + "/displays.json");
    const auto data = QJsonDocument(settings).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
    {
        emit errorOccurred("The Monitors setting could not be saved.");
        return false;
    }
    if (m_useAllDisplays != all)
    {
        m_useAllDisplays = all;
        emit useAllDisplaysChanged();
    }
    return true;
}
bool NativeManager::displayRequestBusy() const
{
    return m_sessionControl && m_sessionControl->busy();
}
bool NativeManager::requestPrimaryDisplay(const QString &name)
{
    if (!displayArrangementAvailable() || !m_displayLayout)
        return false;
    const auto &outputs = m_displayLayout->outputs();
    if (std::none_of(outputs.cbegin(), outputs.cend(), [&](const DisplayOutput &o) { return o.name == name; }))
        return false;
    if (name == m_displayLayout->primary())
        return true;
    m_displayRequestFailure = "The main display could not be changed.";
    return m_sessionControl->request("primary " + name.toLatin1() + "\n");
}
void NativeManager::setDisplayDetails(const DisplayDetails &details)
{
    if (details.managed == m_displayDetails.managed && details.labels == m_displayDetails.labels &&
        details.available == m_displayDetails.available && details.pending == m_displayDetails.pending &&
        details.modes == m_displayDetails.modes && details.mirrors == m_displayDetails.mirrors)
        return;
    m_displayDetails = details;
    emit displayLayoutChanged();
}
bool NativeManager::displaySwitchingAvailable() const
{
    return m_displayDetails.managed && displayArrangementAvailable();
}
bool NativeManager::setDisplayOn(const QString &name, bool on)
{
    if (!displaySwitchingAvailable() || m_displayDetails.pending)
        return false;
    const auto &outputs = m_displayLayout->outputs();
    const bool isOn = std::any_of(outputs.cbegin(), outputs.cend(), [&](const DisplayOutput &o) { return o.name == name; }) ||
                      std::any_of(m_displayDetails.mirrors.cbegin(), m_displayDetails.mirrors.cend(),
                                  [&](const QVariant &o) { return o.toMap().value("name").toString() == name; });
    const bool isOff = std::any_of(m_displayDetails.available.cbegin(), m_displayDetails.available.cend(),
                                   [&](const QVariant &o) { return o.toMap().value("name").toString() == name; });
    if (!isOn && !isOff)
        return false;
    if (isOn == on)
        return true;
    if (!on && outputs.size() + m_displayDetails.mirrors.size() < 2)
        return false; // One display always stays on.
    m_displayRequestFailure = on ? "The display could not be turned on." : "The display could not be turned off.";
    return m_sessionControl->request("display " + name.toLatin1() + (on ? " on\n" : " off\n"));
}
bool NativeManager::requestDisplaySetting(const QString &name, const QByteArray &setting, const QString &failure)
{
    if (!displaySwitchingAvailable() || m_displayDetails.pending)
        return false;
    const auto &outputs = m_displayLayout->outputs();
    if (std::none_of(outputs.cbegin(), outputs.cend(), [&](const DisplayOutput &o) { return o.name == name; }))
        return false;
    m_displayRequestFailure = failure;
    return m_sessionControl->request("display " + name.toLatin1() + " " + setting + "\n");
}
bool NativeManager::setDisplayMode(const QString &name, int width, int height, int refresh)
{
    const auto modes = m_displayDetails.modes.value(name).toMap().value("modes").toList();
    const QVariantMap wanted{{"width", width}, {"height", height}, {"refresh", refresh}};
    if (!modes.contains(wanted))
        return false;
    return requestDisplaySetting(name, "mode " + QByteArray::number(width) + "x" + QByteArray::number(height) + "@" +
                                           QByteArray::number(refresh),
                                 "The resolution could not be changed.");
}
bool NativeManager::setDisplayRotation(const QString &name, const QString &transform)
{
    static const QStringList rotations{"normal", "90", "180", "270"};
    if (!rotations.contains(transform))
        return false;
    return requestDisplaySetting(name, "rotate " + transform.toLatin1(), "The display could not be rotated.");
}
bool NativeManager::setDisplayScale(const QString &name, double scale)
{
    if (!(scale >= 0.5 && scale <= 4))
        return false;
    return requestDisplaySetting(name, "scale " + QByteArray::number(scale, 'f', 2),
                                 "The display size could not be changed.");
}
bool NativeManager::setDisplayPosition(const QString &name, int x, int y)
{
    if (x < -16384 || x > 16384 || y < -16384 || y > 16384 || !m_displayLayout || m_displayLayout->outputs().size() < 2)
        return false;
    return requestDisplaySetting(name, "position " + QByteArray::number(x) + "," + QByteArray::number(y),
                                 "The displays could not be arranged that way.");
}
bool NativeManager::setDisplayMirroring(bool on)
{
    if (!displaySwitchingAvailable() || m_displayDetails.pending)
        return false;
    const bool mirroring = !m_displayDetails.mirrors.isEmpty();
    if (mirroring == on)
        return true;
    if (on && m_displayLayout->outputs().size() < 2)
        return false;
    m_displayRequestFailure = on ? "The displays could not be mirrored." : "Mirroring could not be turned off.";
    return m_sessionControl->request(on ? "display mirror on\n" : "display mirror off\n");
}
bool NativeManager::keepDisplayChange()
{
    if (!displaySwitchingAvailable() || !m_displayDetails.pending)
        return false;
    m_displayRequestFailure = "The display setting could not be saved, so it was undone.";
    return m_sessionControl->request("display keep\n");
}
bool NativeManager::revertDisplayChange()
{
    if (!displaySwitchingAvailable() || !m_displayDetails.pending)
        return false;
    m_displayRequestFailure.clear(); // The supervisor reverts by itself in time anyway.
    return m_sessionControl->request("display revert\n");
}
DisplayLayout NativeManager::effectiveDisplayLayout() const
{
    return m_displayLayout ? *m_displayLayout : DisplayLayout::single(m_view->size());
}
bool NativeManager::mirroredDisplays() const
{
    return m_displayLayout && m_displayLayout->mode() == DisplayLayout::Mode::Mirror;
}
QRect NativeManager::windowScreen(const ManagedWindow *window) const
{
    return effectiveDisplayLayout().screenForWindow(QRect(window->x(),window->y(),window->width(),window->height()));
}
void NativeManager::refitFullScreens()
{
    const auto layout=effectiveDisplayLayout();
    for(auto *window:m_windows) if(window->fullScreen && window->top) {
        window->fullScreenGeometry=layout.screenForWindow(window->fullScreenGeometry);
        window->top->sendConfigure(window->fullScreenGeometry.size(),configureStates(window));
        emit window->changed();
        queueClientFlush();
    }
}
void NativeManager::setDisplayLayout(const DisplayLayout &layout)
{
    if (m_state.move)
        finishWindowMove(m_state.move->window.value, false);
    const auto previous=effectiveDisplayLayout();
    const bool hadLayout = m_displayLayout.has_value();
    const bool extended = previous.mode() == DisplayLayout::Mode::Extend && layout.mode() == DisplayLayout::Mode::Extend;
    const bool rememberDisconnected = extended && m_displayDetails.mirrors.isEmpty();
    {
        // Publish the monitor selections after all windows have their final positions.
        QScopedValueRollback<bool> defer(m_synchronizationDeferred, true);
        // Before the windows are rescued, so the policy still sees which screen each was showing on.
        updateScreens(layout);
        m_displayLayout=layout;
        m_desktopItems->setDisplayLayout(layout);
        for(auto *window:m_windows) {
            // Fullscreen content size is observed at the retained normal-window
            // position. Combining those values can select a different monitor at a
            // boundary; the stored fullscreen rectangle identifies the real one.
            const auto oldScreen=window->fullScreen ? window->fullScreenGeometry
                : previous.screenForWindow(QRect(window->x(),window->y(),window->width(),window->height()));
            QPoint position(window->x(), window->y());
            const QSize size(window->width(), window->height());
            const auto oldOutput = std::find_if(previous.outputs().cbegin(), previous.outputs().cend(),
                                               [&](const DisplayOutput &output) { return output.logical == oldScreen; });
            const auto *continuing = extended && oldOutput != previous.outputs().cend()
                ? layout.matchingOutput(*oldOutput) : nullptr;
            // Keep the first home across any number of fallback displays. A later
            // hotplug may renumber DisplayPort connectors, so prefer EDID when known.
            if (rememberDisconnected && hadLayout && oldOutput != previous.outputs().cend() && !continuing &&
                !window->disconnectedPlacement)
            {
                const auto normalSize = window->fullScreen && window->restoreSize.isValid() ? window->restoreSize : size;
                window->disconnectedPlacement = ManagedWindow::DisconnectedPlacement{
                    *oldOutput, position - oldScreen.topLeft(), normalSize};
            }
            const auto *returning = rememberDisconnected && window->disconnectedPlacement
                ? layout.matchingOutput(window->disconnectedPlacement->output) : nullptr;
            const auto *destinationOutput = returning ? returning : continuing;
            const auto destination = destinationOutput ? destinationOutput->logical : QRect();
            QSize requestedSize = size;
            if (returning)
            {
                position = destination.topLeft() + window->disconnectedPlacement->offset;
                requestedSize = window->disconnectedPlacement->size;
                window->disconnectedPlacement.reset();
                if (window->fullScreen)
                    window->restoreSize = requestedSize;
            }
            else if (continuing)
                position += destination.topLeft() - oldScreen.topLeft();
            const auto reachable = layout.reachablePosition(position, size);
            if (window->fullScreen && (destination.isEmpty() || reachable != position || returning))
                window->restoreNeedsRescue = true;
            if (!returning && reachable != position)
                position = layout.reachablePosition(position, size, true);
            // A rescued window may have shrunk. Restore its normal size if it fits
            // on the returning screen, and otherwise keep both its grips reachable.
            const auto screen = returning ? destination : layout.screenForWindow(QRect(position, size));
            auto fit = window->fullScreen ? window->restoreSize : size;
            if (!window->fullScreen && window->top && window->canResize())
            {
                fit = boundedContentSize(requestedSize.boundedTo(QSize(screen.width() - 12, screen.height() - 60)),
                                         window->top->minSize(), window->top->maxSize());
                if (fit != size)
                {
                    window->top->sendConfigure(fit, configureStates(window));
                    queueClientFlush();
                    if (!returning)
                        position = layout.reachablePosition(position, fit, true);
                }
            }
            if (returning)
                position = DisplayLayout::reachablePositionOn(destination, position, fit.isValid() ? fit : size, true);
            // A visible window should stay visible on return, even if the
            // fallback display was showing a different workspace.
            dispatch(SetPosition{window->identity, {position.x(), position.y()}, returning && window->shown()});
            if(window->fullScreen) window->fullScreenGeometry=destination.isEmpty()?layout.primaryRect():destination;
        }
        refitFullScreens();
    }
    synchronize();
    // A client that fixed its size too big for the remaining monitor goes full screen there.
    for(auto *window:m_windows)
        if(!window->fullScreen && oversizedFixedWindow(window))
            setFullScreen(window,true,nullptr);
    emit displayLayoutChanged();
}
void NativeManager::rescueRestoredWindow(ManagedWindow *window)
{
    if(!window || !window->restoreNeedsRescue || window->fullScreen || !window->top || window->top->fullscreen())
        return;
    window->restoreNeedsRescue=false;
    const auto size=window->restoreSize.isValid()?window->restoreSize:QSize(window->width(),window->height());
    const auto position=effectiveDisplayLayout().reachablePosition({window->x(),window->y()},size,true);
    dispatch(SetPosition{window->identity,{position.x(),position.y()}});
}
void NativeManager::moveWindow(qulonglong id, int x, int y)
{
    if (shellModal())
        return;
    auto *window = find(id);
    if (!window)
        return;
    const auto position = effectiveDisplayLayout().reachablePosition({x, y}, {window->width(), window->height()});
    if (position != QPoint(window->x(), window->y()))
        window->disconnectedPlacement.reset();
    dispatch(SetPosition{{id}, {position.x(), position.y()}});
}
QRect NativeManager::windowMoveRect() const
{
    if (m_shellMoveItem)
        return m_shellMoveRect;
    if (!m_state.move)
        return {};
    const auto *window = find(m_state.move->window.value);
    if (!window)
        return {};
    const bool chrome = window->serverDecorated() && !window->fullScreen;
    return QRect(QPoint(m_state.move->preview.x, m_state.move->preview.y),
                 QSize(window->width() + (chrome ? 6 : 0),
                       chrome && window->collapsed() ? 23 : window->height() + (chrome ? 27 : 0)));
}
qulonglong NativeManager::windowMoveGeneration() const { return m_moveSnapshot->generation; }
void NativeManager::captureMoveOutline()
{
    if (m_movePreviewVisible)
        return;
    // The first displaced sample needs four small XOR strips. Clean title-bar
    // clicks need no framebuffer readback, and the preview is hidden during capture.
    m_moveSnapshot->image = m_view->grabWindow();
    m_moveSnapshot->scale = m_view->devicePixelRatio();
    ++m_moveSnapshot->generation;
    m_movePreviewVisible = true;
}
void NativeManager::beginWindowMove(qulonglong id, QPointF pointer)
{
    endShellWindowMove(false);
    const auto *window = find(id);
    if (!window || window->fullScreen || window->shadeInMotion || shellModal() || m_nativeDragging)
        return;
    activate(id);
    if (!window->active() || m_state.move)
        return;
    m_movePointerOrigin = pointer;
    dispatch(BeginWindowMove{{id}});
}
void NativeManager::updateWindowMove(QPointF pointer)
{
    if (m_shellMoveItem)
    {
        const auto position = effectiveDisplayLayout().reachablePosition(
            (m_shellMoveOrigin + pointer - m_movePointerOrigin).toPoint(), m_shellMoveRect.size());
        if (position == m_shellMoveRect.topLeft())
            return;
        captureMoveOutline();
        m_shellMoveRect.moveTopLeft(position);
        emit windowMoveChanged();
        return;
    }
    if (!m_state.move)
        return;
    const auto *window = find(m_state.move->window.value);
    if (!window)
        return;
    const QPoint origin(m_state.move->origin.x, m_state.move->origin.y);
    const auto position = effectiveDisplayLayout().reachablePosition(
        origin + (pointer - m_movePointerOrigin).toPoint(), {window->width(), window->height()});
    if (update_move_preview(m_state, window->identity, {position.x(), position.y()}))
    {
        captureMoveOutline();
        emit windowMoveChanged();
    }
}
void NativeManager::finishWindowMove(qulonglong id, bool commit)
{
    if (!m_state.move || m_state.move->window != WindowId{id})
        return;
    if (commit && m_state.move->preview != m_state.move->origin)
        if (auto *window = find(id))
            window->disconnectedPlacement.reset();
    dispatch(EndWindowMove{{id}, commit});
    // A cancelled CSD grab remains suppressed until its physical release as Qt's
    // shell integration still owns that grab. Its later moveItem writes are ignored.
}
void NativeManager::beginShellWindowMove(QQuickItem *item, QPointF pointer)
{
    if (!item || item->window() != m_view || !item->isVisible() || !item->parentItem() ||
        shellModal() || menuOpen() || m_nativeDragging || windowMoveActive())
        return;
    m_shellMoveItem = item;
    m_shellMoveOrigin = item->mapToScene(QPointF());
    m_shellMoveRect = QRect(m_shellMoveOrigin.toPoint(), QSize(qRound(item->width()), qRound(item->height())));
    m_movePointerOrigin = pointer;
    const auto cancel = [this] { endShellWindowMove(false); };
    m_shellMoveConnections = {
        connect(this, &NativeManager::contextChanged, this, [this, active = activeWindowId()] {
            if (activeWindowId() != active)
                endShellWindowMove(false);
        }),
        connect(item, &QObject::destroyed, this, cancel),
        connect(item, &QQuickItem::visibleChanged, this, cancel),
        connect(item, &QQuickItem::parentChanged, this, cancel),
        connect(item, &QQuickItem::widthChanged, this, cancel),
        connect(item, &QQuickItem::heightChanged, this, cancel),
        connect(item, &QQuickItem::xChanged, this, cancel),
        connect(item, &QQuickItem::yChanged, this, cancel)};
    emit windowMoveChanged();
}
void NativeManager::finishShellWindowMove(QQuickItem *item, bool commit)
{
    if (item && item == m_shellMoveItem)
        endShellWindowMove(commit);
}
void NativeManager::endShellWindowMove(bool commit)
{
    if (m_shellMoveConnections.isEmpty())
        return;
    const auto item = m_shellMoveItem;
    const auto position = m_shellMoveRect.topLeft();
    for (const auto &connection : std::as_const(m_shellMoveConnections))
        disconnect(connection);
    m_shellMoveConnections.clear();
    m_shellMoveItem.clear();
    m_shellMoveRect = {};
    m_moveSnapshot->image = {};
    m_movePreviewVisible = false;
    if (commit && item && item->parentItem())
    {
        const auto local = item->parentItem()->mapFromScene(position);
        // A user move replaces initial centering bindings, as QML drag.target did.
        QQmlProperty::write(item, "x", local.x());
        QQmlProperty::write(item, "y", local.y());
    }
    emit windowMoveChanged();
}
void NativeManager::clientMovePosition(qulonglong id, int x, int y)
{
    if (m_clientMoveWindow != id)
        moveWindow(id, x, y);
}
void NativeManager::resizeWindow(qulonglong id, int width, int height)
{
    auto *w = find(id);
    if (!w || !w->top || !w->canResize() || w->fullScreen || w->shadeInMotion || shellModal())
        return;
    const auto size = boundedContentSize({width, height}, w->top->minSize(), w->top->maxSize());
    if (w->disconnectedPlacement)
        w->disconnectedPlacement->size = size;
    w->top->sendConfigure(size, configureStates(w));
    queueClientFlush();
}
QList<QWaylandXdgToplevel::State> NativeManager::configureStates(const ManagedWindow *w) const
{
    // states() is what the client has acknowledged. A new window's activation
    // or full screen can still be in flight when another configure follows;
    // resend what this manager last decided instead of dropping it.
    auto states = w->top->states();
    states.removeAll(QWaylandXdgToplevel::ActivatedState);
    states.removeAll(QWaylandXdgToplevel::FullscreenState);
    if (w->configuredActive)
        states.push_back(QWaylandXdgToplevel::ActivatedState);
    if (w->fullScreen)
        states.push_back(QWaylandXdgToplevel::FullscreenState);
    return states;
}
QRect NativeManager::requestedScreen(QWaylandOutput *output) const
{
    if (!output || !m_compositor || !m_compositor->outputs().contains(output) ||
        output->property("platinumRetired").toBool())
        return {};
    const auto name=output->property("platinumDisplayName").toString();
    const auto layout=effectiveDisplayLayout();
    for (const auto &description : layout.outputs())
        if (description.name == name)
            return description.logical;
    return {};
}
QWaylandOutput *NativeManager::outputForScreen(const QRect &screen) const
{
    if (!m_compositor)
        return nullptr;
    const auto layout = effectiveDisplayLayout(); // outputs() refers into it: keep it alive.
    for (const auto &description : layout.outputs())
        if (description.logical == screen)
            for (auto *output : m_compositor->outputs())
                if (!output->property("platinumRetired").toBool() &&
                    output->property("platinumDisplayName").toString() == description.name)
                    return output;
    return m_compositor->defaultOutput();
}
bool NativeManager::oversizedFixedWindow(const ManagedWindow *w) const
{
    // A main window whose client fixed its size (minimum = maximum) larger than its screen leaves
    // below the menu bar and a title bar: games (Daggerfall Unity's launcher, 2026-10-22) whose
    // "windowed" size is the screen's. Framed, part of it would be off-screen and unreachable.
    if (!w || !w->top || w->modal() || w->top->parentToplevel())
        return false;
    const auto size = w->top->maxSize();
    if (size.isEmpty() || w->top->minSize() != size)
        return false;
    const auto screen = windowScreen(w);
    const int chrome = platinumMenuBarHeight + 22;
    return size.width() > screen.width() || size.height() + chrome > screen.height();
}
void NativeManager::setFullScreen(ManagedWindow *w, bool fullScreen, QWaylandOutput *requested)
{
    if (!w || !w->top)
        return;
    if (m_state.move && m_state.move->window == w->identity)
        finishWindowMove(w->id(), false);
    // Too big to show framed (Lily Hewitt, 2026-10-22: such windows open full screen); a request to
    // leave full screen keeps it there while the window cannot fit.
    if (!fullScreen && oversizedFixedWindow(w))
        fullScreen = true;
    const bool entering = fullScreen && !w->fullScreen;
    const bool changedMode = fullScreen != w->fullScreen;
    const auto previousScreen = w->fullScreenGeometry;
    // xdg-shell requires a configure in reply even when nothing changes.
    if (entering)
    {
        w->restoreSize = QSize(w->width(), w->height());
        w->fullScreenGeometry = windowScreen(w);
        w->fullScreen = true;
    }
    else if (!fullScreen && w->fullScreen)
        w->fullScreen = false;
    if (fullScreen) {
        const auto target=requestedScreen(requested);
        if(!target.isEmpty()) w->fullScreenGeometry=target;
    }
    if (entering)
        activate(w->id());
    const auto size = w->fullScreen ? w->fullScreenGeometry.size()
                      : w->restoreSize.isValid() ? w->restoreSize
                                                 : QSize(w->width(), w->height());
    w->top->sendConfigure(size, configureStates(w));
    emit w->changed();
    if (m_state.screens.size() > 1 && (changedMode || w->fullScreenGeometry != previousScreen))
        synchronize();
    queueClientFlush();
    if(!w->fullScreen)
        QTimer::singleShot(0,w,[this,w]{rescueRestoredWindow(w);});
}
void NativeManager::zoom(qulonglong id, QPointF pointer)
{
    auto *w = find(id);
    if (!w || !w->canZoom() || w->shadeInMotion || shellModal())
        return;
    if (w->zoomed)
    {
        resizeWindow(id, w->userSize.width(), w->userSize.height());
        if (const auto from = std::exchange(w->userPosition, std::nullopt))
            moveWindow(id, from->x(), from->y());
        w->zoomed = false;
        m_interfaceSounds->play("wzmi");
    }
    else
    {
        w->userSize = QSize(w->width(), w->height());
        // The zoom box's screen (a big window dragged partly onto a small display zooms there),
        // else the window's. A window that would run off that screen moves onto it.
        const bool clicked = !qIsNaN(pointer.x()) && !qIsNaN(pointer.y());
        const auto screen = clicked ? effectiveDisplayLayout().screenForWindow(QRect(pointer.toPoint(), QSize(1, 1)))
                                    : windowScreen(w);
        const int width = std::min(850, screen.width() - 110), height = std::max(120, screen.height() - 140);
        const int top = screen.y() + platinumMenuBarHeight;
        const QPoint fitted(std::clamp(w->x(), screen.x(), std::max(screen.x(), screen.right() + 1 - width)),
                            std::clamp(w->y(), top, std::max(top, screen.bottom() + 1 - height)));
        w->userPosition.reset();
        if (clicked && fitted != QPoint(w->x(), w->y()))
        {
            w->userPosition = QPoint(w->x(), w->y());
            moveWindow(id, fitted.x(), fitted.y());
        }
        resizeWindow(id, width, height);
        w->zoomed = true;
        m_interfaceSounds->play("wzmo");
    }
}
void NativeManager::fillScreen(qulonglong id, QPointF pointer)
{
    auto *w = find(id);
    if (!w || !w->top || !w->canResize() || w->fullScreen || shellModal())
        return;
    if (!qIsNaN(pointer.x()) && !qIsNaN(pointer.y()))
        w->fillPointer = pointer;
    if (w->collapsed() && !w->shadeInMotion)
        dispatch(SetCollapsed{{id}, false});
    if (w->shadeInMotion)
    {
        w->fillPending = true;
        return;
    }
    const auto clicked = std::exchange(w->fillPointer, std::nullopt);
    // The screen the click was on (a big window dragged partly onto a small display fills that
    // display; Lily Hewitt, 2026-11-15), else the window's; below the menu bar on the main one,
    // with the frame's chrome inside too.
    const auto screen = clicked ? effectiveDisplayLayout().screenForWindow(QRect(clicked->toPoint(), QSize(1, 1)))
                                : windowScreen(w);
    const int top = screen.y() + platinumMenuBarHeight;
    const QPoint position(w->x(), w->y());
    if (w->filled && position == w->filledAt)
    {
        w->filled = false;
        resizeWindow(id, w->filledRestore.width(), w->filledRestore.height());
        moveWindow(id, w->filledRestore.x(), w->filledRestore.y());
        m_interfaceSounds->play("wzmi");
        return;
    }
    const int frameWidth = w->serverDecorated() ? 6 : 0, frameHeight = w->serverDecorated() ? 27 : 0;
    if (w->filled)
    {
        // Dragged since it filled (onto another display, say; Lily Hewitt, 2026-11-17): fill again
        // where it is, as 9.2.2's zoom box goes to the standard state from anywhere else, and take
        // the size to go back to along, at the same place on this screen.
        const QPoint place = w->filledRestore.topLeft() - w->filledAt + QPoint(screen.x(), top);
        const QSize size = w->filledRestore.size();
        w->filledRestore = QRect(QPoint(std::clamp(place.x(), screen.x(), std::max(screen.x(), screen.right() + 1 - size.width() - frameWidth)),
                                        std::clamp(place.y(), top, std::max(top, screen.bottom() + 1 - size.height() - frameHeight))),
                                 size);
    }
    else
        w->filledRestore = QRect(position, QSize(w->width(), w->height()));
    w->filled = true;
    w->zoomed = false;
    moveWindow(id, screen.x(), top);
    w->filledAt = QPoint(w->x(), w->y());
    resizeWindow(id, screen.width() - frameWidth, screen.y() + screen.height() - top - frameHeight);
    m_interfaceSounds->play("wzmo");
}
void NativeManager::closeWindow(qulonglong id)
{
    if (shellModal())
        return;
    activate(id);
    if (m_state.active.window != WindowId{id})
        return;
    auto *w = find(id);
    if (w && w->top)
        w->top->sendClose();
    queueClientFlush();
}
bool NativeManager::canCloseActiveWindow() const
{
    const auto *window = m_state.active.window ? find(m_state.active.window->value) : nullptr;
    return window && window->top && !window->modal() && !window->shadeInMotion && !shellModal();
}
void NativeManager::closeActiveWindow(qulonglong expected)
{
    if ((!expected || expected == activeWindowId()) && canCloseActiveWindow())
        closeWindow(m_state.active.window->value);
}
void NativeManager::hideApplication()
{
    if (shellModal())
        return;
    if (m_state.active.application)
        dispatch(HideApplication{*m_state.active.application});
}
void NativeManager::hideOtherApplications()
{
    if (shellModal() || !m_state.active.application)
        return;
    const auto active = *m_state.active.application;
    std::vector<ApplicationId> others;
    for (const auto &[id, application] : m_state.applications)
        if (id != active && !application.hidden)
            others.push_back(id);
    {
        QScopedValueRollback<bool> defer(m_synchronizationDeferred, true);
        for (const auto id : others)
            dispatch(HideApplication{id});
    }
    synchronize();
}
void NativeManager::showAllApplications()
{
    if (shellModal())
        return;
    std::vector<ApplicationId> hidden;
    for (const auto &[id, application] : m_state.applications)
        if (application.hidden)
            hidden.push_back(id);
    {
        QScopedValueRollback<bool> defer(m_synchronizationDeferred, true);
        for (const auto id : hidden)
            dispatch(ShowApplication{id});
    }
    synchronize();
}
void NativeManager::requestQuitActiveApplication()
{
    if (shellModal() || menuOpen() || m_nativeDragging || !m_state.active.application)
        return;
    const auto application = *m_state.active.application;
    if (application == m_desktopApplication && m_desktopItems->busy())
        return;
    // An application dialog owns its save/cancel decision. Do not close it or
    // issue a second batch of requests while it is asking for that decision.
    for (const auto &[_, state] : m_state.windows)
        if (state.application == application && state.modal)
            return;
    // Wayland has no generic application-Quit request. Close its independent
    // toplevels normally; the client decides whether to save, cancel or retain
    // a background process. Descendant utility/dialog windows follow the owner.
    const auto ids = m_state.applications.at(application).windows_back_to_front;
    for (auto iterator = ids.rbegin(); iterator != ids.rend(); ++iterator)
    {
        auto state = m_state.windows.find(*iterator);
        if (state == m_state.windows.end() || state->second.parent)
            continue;
        auto *window = find(iterator->value);
        if (window && window->top)
            window->top->sendClose();
    }
    queueClientFlush();
}
bool NativeManager::pointerCaptureAvailable() const
{
    return m_pointerConstraints && m_pointerConstraints->available();
}
bool NativeManager::pointerCaptured() const
{
    return m_pointerConstraints && m_pointerConstraints->captured();
}
bool NativeManager::idleInhibitAvailable() const
{
    return m_idle && m_idle->available();
}
bool NativeManager::idleInhibited() const
{
    return m_idle && m_idle->inhibited();
}
QObject *NativeManager::notifications() const
{
    return m_notifications;
}
QObject *NativeManager::statusItems() const
{
    return m_statusItems;
}
void NativeManager::releasePointerCapture()
{
    if (m_pointerConstraints)
        m_pointerConstraints->release();
}
void NativeManager::beginMenu()
{
    if (shellModal())
        return;
    if (!m_state.menu && m_state.active.application)
        dispatch(BeginMenuTracking{{++m_nextTracking}});
}
void NativeManager::endMenu()
{
    if (m_state.menu)
        dispatch(EndMenuTracking{m_state.menu->id});
}
void NativeManager::setX11Bridge(X11Bridge *bridge)
{
    Q_ASSERT(!m_x11);
    m_x11 = bridge;
    connect(bridge, &X11Bridge::failed, this, &NativeManager::errorOccurred);
    // Games through X11 (Wine, Proton) open on its primary output: the main display, with the menu bar.
    const auto followMainDisplay = [this] { m_x11->setMainOutput(effectiveDisplayLayout().primary()); };
    connect(this, &NativeManager::displayLayoutChanged, bridge, followMainDisplay);
    followMainDisplay();
    connect(bridge, &X11Bridge::changed, this, [this] {
        if (m_x11->starting())
            return;
        configureWalletEnvironment();
        drainPendingLaunches();
        synchronize(); // Persist ready/failed display status as well as windows.
        emit contextChanged();
    });
}
void NativeManager::initializeWallet()
{
    // Native tests and windowed/nested sessions never opt in through inherited markers.
    if (!m_compositor || !m_normalApplicationSettings || m_wallet ||
        qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST") == "1" ||
        qEnvironmentVariable("PLATINUM_WALLET_REQUESTED") != "1")
        return;
    m_walletRequested = true;
    if (qEnvironmentVariable("PLATINUM_WALLET_SERVICES") != "1")
        return; // Preserve the launcher's reason; recognized apps cannot silently downgrade.
    m_wallet = new WalletActivation(QDBusConnection::sessionBus(), this);
    connect(m_wallet, &WalletActivation::changed, this, [this] {
        if (!m_wallet->pending()) {
            drainPendingLaunches();
            synchronize();
        }
    });
    configureWalletEnvironment();
}
void NativeManager::configureWalletEnvironment()
{
    if (!m_wallet || (m_x11 && m_x11->starting()))
        return;
    auto environment = nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(), QString::fromUtf8(m_compositor->socketName()),
        m_profile, QCoreApplication::applicationDirPath() + "/plugins", true);
    if (m_x11) m_x11->applyTo(environment);
    m_wallet->configure(environment);
}
void NativeManager::drainPendingLaunches()
{
    if ((m_x11 && m_x11->starting()) || (m_wallet && m_wallet->pending()))
        return;
    const auto queued = std::exchange(m_pendingLaunches, {});
    for (const auto &request : queued)
        launch(request.program, request.arguments, request.directory, request.existingSettings);
}
bool NativeManager::launch(QString program, QStringList arguments, QString directory,
                           bool existingApplicationSettings)
{
    if (!m_compositor)
    {
        emit errorOccurred("Applications require the native nested session.");
        return false;
    }
    if ((m_x11 && m_x11->starting()) || (m_wallet && m_wallet->pending())) {
        m_pendingLaunches.push_back({program, arguments, directory, existingApplicationSettings});
        return true;
    }
    QString appearanceError;
    if (!prepareApplicationAppearance(m_profile, appearanceError))
    {
        emit errorOccurred(appearanceError);
        return false;
    }
    // Platinum Dreams' own applications (Finder, Editor, Puzzle) keep their state in the session
    // profile; everything else may use the user's own settings folders.
    static const QStringList ownedApplications{"frankenstein-finder", "frankenstein-editor", "frankenstein-puzzle",
                                               "platinum-app-store"};
    const QFileInfo executable(program);
    const bool owned = ownedApplications.contains(executable.fileName()) &&
                       executable.canonicalPath() == QFileInfo(QCoreApplication::applicationDirPath()).canonicalFilePath();
    const bool userSettings = (m_normalApplicationSettings && !owned) || existingApplicationSettings;
    QProcess process;
    auto environment = nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(), QString::fromUtf8(m_compositor->socketName()),
        m_profile, QCoreApplication::applicationDirPath() + "/plugins", userSettings);
    if (m_normalApplicationSettings && !owned)
    {
        // GTK reads the user's own gtk.css; the Platinum look comes from a private theme instead.
        const auto themeData = preparePrivateGtkTheme(m_profile, appearanceError);
        if (themeData.isEmpty())
        {
            emit errorOccurred(appearanceError);
            return false;
        }
        environment.insert("GTK_THEME", privateGtkThemeName);
        const auto dataDirectories = environment.value("XDG_DATA_DIRS", "/usr/local/share:/usr/share");
        environment.insert("XDG_DATA_DIRS", themeData + ":" + dataDirectories);
    }
    if (m_x11)
        m_x11->applyTo(environment);
    // KDE's password window is Qt Quick: with our widget style named it looked for a Quick style of
    // that name and crashed, and shared-memory buffers gave it no OpenGL (found in a VM, update 44).
    if (executable.fileName() == "polkit-kde-authentication-agent-1")
    {
        environment.remove("QT_STYLE_OVERRIDE");
        environment.insert("QT_QUICK_BACKEND", "software");
    }
    const bool walletSettings = m_normalApplicationSettings && !owned;
    if (!configureKnownApplicationBackend(program, arguments, environment, appearanceError,
                                         walletSettings && m_wallet && m_wallet->ready(),
                                         walletSettings && m_walletRequested)) {
        const auto reason = m_wallet ? m_wallet->error() : qEnvironmentVariable("PLATINUM_WALLET_ERROR");
        if (!reason.isEmpty()) appearanceError += " " + reason;
        emit errorOccurred(appearanceError);
        return false;
    }
    // Let Firefox draw its tab strip, without GTK's separate title row, inside our
    // outer frame. The owned profile also hides its duplicate caption buttons.
    if (firefoxLaunch(program))
        environment.insert("MOZ_GTK_TITLEBAR_DECORATION", "client");
    configureKnownEmulatorEnvironment(program, environment);
    for (const auto &subdirectory : {"config", "cache", "data"})
        if (!QDir().mkpath(m_profile + "/" + subdirectory))
        {
            emit errorOccurred("The session's application profile could not be created.");
            return false;
        }
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(directory.isEmpty() ? m_workspace : directory);
    process.setProgram(program);
    process.setArguments(arguments);
    if (!process.startDetached())
    {
        emit errorOccurred(program + ": " + process.errorString());
        return false;
    }
    return true;
}
// Outside Plasma nothing starts a polkit authentication agent, so pkexec could not ask for a
// password at all: Software Update said "not accepted" with no box to type in (Lily Hewitt, update 43).
// The first installed agent starts once, as an application of this session, so its password window
// is a Platinum window; polkit registers one agent per session and a second one exits.
void NativeManager::startAuthenticationAgent()
{
    for (const auto &agent : m_authenticationAgents)
        if (QFileInfo(agent).isExecutable())
        {
            launch(agent, {}, {}, true);
            return;
        }
    qWarning("No polkit authentication agent is installed; Software Update cannot ask for a password.");
}
bool NativeManager::authenticationAgentClient(qint64 pid) const
{
    if (pid <= 0)
        return false;
    const auto running = QFileInfo(QString("/proc/%1/exe").arg(pid)).symLinkTarget();
    return !running.isEmpty() &&
           std::any_of(m_authenticationAgents.cbegin(), m_authenticationAgents.cend(),
                       [&running](const QString &agent) { return QFileInfo(agent).canonicalFilePath() == running; });
}
void NativeManager::launchFinder(QString path)
{
    if (path.isEmpty())
        path = m_workspace;
    QStringList arguments{"--root", m_workspace, "--profile", m_profile, "--open", path};
    if (!FinderPlaces::trash.isEmpty())
        arguments << "--trash" << FinderPlaces::trash;
    for (const auto &volume : FinderPlaces::volumes)
        arguments << "--volume" << volume;
    if (FinderPlaces::wholeComputer)
        arguments << "--whole-computer";
    launch(QCoreApplication::applicationDirPath() + "/frankenstein-finder", arguments);
}
void NativeManager::showFinder()
{
    if (shellModal())
        return;
    if (m_state.applications.at(m_desktopApplication).windows_back_to_front.empty())
        launchFinder();
    else
        dispatch(ActivateApplication{m_desktopApplication});
}
void NativeManager::launchTerminal()
{
    auto command = terminalCommand(qEnvironmentVariable("PATH", "/usr/local/bin:/usr/bin"),
                                   qEnvironmentVariable("TERMINAL"));
    if (command.isEmpty())
    {
        emit errorOccurred("No terminal application is installed. Install one, such as Konsole or foot.");
        return;
    }
    const auto program = command.takeFirst();
    launch(program, command);
}
void NativeManager::launchPuzzle()
{
    launch(QCoreApplication::applicationDirPath() + "/frankenstein-puzzle", {});
}
void NativeManager::launchSnapshot()
{
    // Qt's camera support is optional, so an update never needs software that isn't installed
    // (Software Update refuses that): without it, say what to install.
    if (!QFileInfo::exists("/usr/lib/libQt6MultimediaWidgets.so.6") ||
        !QFileInfo::exists("/usr/lib/qt6/plugins/multimedia/libffmpegmediaplugin.so"))
    {
        emit errorOccurred("Snapshot needs Qt’s camera support, which isn’t installed. Install "
                           "qt6-multimedia-ffmpeg in the App Store (or in Terminal: sudo pacman -S "
                           "qt6-multimedia-ffmpeg v4l-utils), then open Snapshot again.");
        return;
    }
    launch(QCoreApplication::applicationDirPath() + "/platinum-snapshot", {});
}
void NativeManager::launchAppStore()
{
    launch(QCoreApplication::applicationDirPath() + "/platinum-app-store", {});
}
void NativeManager::launchTrash()
{
    const auto path = FinderPlaces::trashFor(m_profile) + "/files";
    QDir().mkpath(path);
    launchFinder(path);
}
bool NativeManager::eventFilter(QObject *object, QEvent *event)
{
    if (object == m_view && m_shellMoveItem)
    {
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)
        {
            endShellWindowMove(false);
            return true;
        }
        if (event->type() == QEvent::UngrabMouse || event->type() == QEvent::WindowDeactivate ||
            event->type() == QEvent::Hide || event->type() == QEvent::TouchCancel)
            endShellWindowMove(false);
        else if (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonRelease)
        {
            auto *mouse = static_cast<QMouseEvent *>(event);
            updateWindowMove(mouse->position());
            if (event->type() == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton)
                endShellWindowMove(true);
        }
        else if (event->type() == QEvent::TouchUpdate || event->type() == QEvent::TouchEnd)
        {
            auto *touch = static_cast<QTouchEvent *>(event);
            if (!touch->points().isEmpty())
                updateWindowMove(touch->points().first().position());
            if (event->type() == QEvent::TouchEnd)
                endShellWindowMove(true);
        }
    }
    if (object == m_view && m_clientMoveWindow &&
        ((event->type() == QEvent::MouseButtonRelease &&
          static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) ||
         event->type() == QEvent::TouchEnd || event->type() == QEvent::TouchCancel ||
         event->type() == QEvent::UngrabMouse || event->type() == QEvent::WindowDeactivate ||
         event->type() == QEvent::Hide))
    {
        const auto generation = m_clientMoveGeneration;
        QTimer::singleShot(0, this, [this, generation]
                           { if (generation == m_clientMoveGeneration) m_clientMoveWindow = 0; });
    }
    if (object == m_view && m_state.move)
    {
        const auto id = m_state.move->window.value;
        if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)
        {
            finishWindowMove(id, false);
            return true;
        }
        if (event->type() == QEvent::UngrabMouse || event->type() == QEvent::WindowDeactivate ||
            event->type() == QEvent::Hide || event->type() == QEvent::TouchCancel)
            finishWindowMove(id, false);
        else if (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonRelease)
        {
            auto *mouse = static_cast<QMouseEvent *>(event);
            updateWindowMove(mouse->position());
            if (event->type() == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton)
                finishWindowMove(id);
            // Still deliver release to the QML/Qt grab owner so it resets its pressed state.
        }
        else if (event->type() == QEvent::TouchUpdate || event->type() == QEvent::TouchEnd)
        {
            auto *touch = static_cast<QTouchEvent *>(event);
            if (!touch->points().isEmpty())
                updateWindowMove(touch->points().first().position());
            if (event->type() == QEvent::TouchEnd)
                finishWindowMove(id);
        }
    }
    if (object == m_view && (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease))
    {
        auto *key = static_cast<QKeyEvent *>(event);
        if (event->type() == QEvent::KeyRelease && key->key() == m_swallowedMenuKey)
        {
            if (!key->isAutoRepeat())
                m_swallowedMenuKey = 0;
            return true;
        }
        const auto code = key->key();
        const bool modifier = code == Qt::Key_Shift || code == Qt::Key_Control || code == Qt::Key_Alt ||
                              code == Qt::Key_Meta || code == Qt::Key_Super_L || code == Qt::Key_Super_R ||
                              code == Qt::Key_AltGr || code == Qt::Key_CapsLock;
        if (event->type() == QEvent::KeyPress && m_shellMenuOpen && !modifier)
        {
            if (m_shellMenuKeyboardMode && (code == Qt::Key_Left || code == Qt::Key_Right ||
                code == Qt::Key_Up || code == Qt::Key_Down || code == Qt::Key_Home ||
                code == Qt::Key_End || code == Qt::Key_Return || code == Qt::Key_Enter || code == Qt::Key_Space))
            {
                m_swallowedMenuKey = code;
                emit shellMenuNavigation(code);
                return true;
            }
            // As in 9.2.2: the key closes the menu and goes nowhere else.
            m_swallowedMenuKey = code;
            emit shellMenuKeyPressed();
            return true;
        }
    }
    if (object == m_view && m_nativeDragging && event->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)
    {
        m_compositor->defaultSeat()->drag()->cancelDrag();
        m_nativeDragging = false;
        m_nativeDragOnDesktop = false;
        m_pendingDesktopDrop = false;
        ++m_dropGeneration;
        m_desktopItems->clearExternalDrag();
        emit nativeDragChanged();
        queueClientFlush();
        // Still forward Escape to the owning client so its QDrag loop exits.
    }
    // A drag started by a finger (the handheld's touchscreen) follows the finger and drops where
    // it lifts, as a mouse drag does; Qt's compositor items only carry pointer drags themselves.
    if (object == m_view && m_nativeDragging && m_compositor &&
        (event->type() == QEvent::TouchUpdate || event->type() == QEvent::TouchEnd))
    {
        auto *touch = static_cast<QTouchEvent *>(event);
        if (!touch->points().isEmpty())
        {
            const auto point = touch->points().first().position();
            const bool desktop = routeNativeDrag(point, touch->modifiers());
            if (event->type() == QEvent::TouchUpdate)
                return true;
            if (desktop && m_dragOrigin)
                m_dragOrigin->setProperty("platinumDeferTouchEnd", true);
            rememberTabDetach(point);
            beginNativeDrop(point.toPoint(), desktop);
            m_compositor->defaultSeat()->drag()->drop();
            queueClientFlush();
        }
        // The client still receives its touch-up, ending its own drag loop.
    }
    if (object == m_view && m_nativeDragging && m_compositor &&
        (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonRelease))
    {
        auto *mouse = static_cast<QMouseEvent *>(event);
        const bool desktop = routeNativeDrag(mouse->position(), mouse->modifiers());
        if (event->type() == QEvent::MouseMove)
            return true;
        if (mouse->button() == Qt::LeftButton)
        {
            rememberTabDetach(mouse->position());
            beginNativeDrop(mouse->position().toPoint(), desktop);
        }
        // Let the source surface item end its grab and dispatch wl_data_device.drop.
    }
    if (object == m_view &&
        (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease ||
         event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease ||
         event->type() == QEvent::MouseMove || event->type() == QEvent::Wheel))
        queueClientFlush();
    if (object == m_view && event->type() == QEvent::DevicePixelRatioChange)
        QTimer::singleShot(0, this, &NativeManager::hostScaleChanged);
    if (object == m_view && event->type() == QEvent::Close && !m_allowExit)
    {
        quitSession("the desktop window was asked to close");
        return true;
    }
    return QAbstractListModel::eventFilter(object, event);
}
void NativeManager::quitSession(const QString &reason)
{
    if (shellModal() || m_desktopItems->busy())
    {
        emit errorOccurred(
            shellModal()
                ? "Finish or cancel the open dialog before ending the session."
                : "Wait for the desktop file operation to finish before ending the session.");
        return;
    }
    if (m_quitting)
        return;
    m_quitting = true;
    qInfo("Session ending: %s (%lld application window(s) asked to close)", qUtf8Printable(reason),
          static_cast<long long>(m_windows.size()));
    if (!m_compositor || m_windows.isEmpty())
    {
        endSession();
        return;
    }
    // Requests only: the application owns its save/cancel decision. Never kill
    // a client to end this nested session. The parent desktop is not involved.
    for (auto *window : QList(m_windows))
        if (window->top)
            window->top->sendClose();
    queueClientFlush();
    auto *timer = new QTimer(this);
    timer->setInterval(150);
    connect(timer, &QTimer::timeout, this,
            [this, timer]
            {
                if (m_windows.isEmpty() && !m_desktopItems->busy() && !shellModal())
                {
                    timer->stop();
                    timer->deleteLater();
                    endSession();
                }
            });
    timer->start();
    QTimer::singleShot(2500, this,
                       [this, timer]
                       {
                           if (m_quitting && !m_allowExit && !m_power->busy())
                           {
                               timer->stop();
                               timer->deleteLater();
                               m_quitting = false;
                               m_pendingPower.reset();
                               if (m_restartingDesktop)
                               {
                                   m_restartingDesktop = false;
                                   QFile::remove(m_profile + "/reopen-after-restart.json");
                               }
                               if (m_enteringGameMode)
                               {
                                   m_enteringGameMode = false;
                                   QFile::remove(m_profile + "/game-mode-request.json");
                               }
                               emit errorOccurred(
                                   "The session remains open. Save or close application windows, "
                                   "then try again.");
                           }
                       });
}
void NativeManager::endSession()
{
    // Restart and Shut Down leave only once logind has accepted; a refusal keeps the session.
    if (m_pendingPower)
    {
        if (!m_power->request(*m_pendingPower))
        {
            m_pendingPower.reset();
            m_quitting = false;
            emit errorOccurred("The computer cannot be restarted or shut down from here.");
        }
        return;
    }
    m_allowExit = true;
    emit sessionEnded(m_enteringGameMode ? GameModeExit : m_restartingDesktop ? RestartDesktopExit : 0);
}
bool NativeManager::restartDesktopAvailable()
{
    return qEnvironmentVariable("PLATINUM_DESKTOP_RESTART") == QString::number(RestartDesktopExit);
}
void NativeManager::restartDesktop(const QStringList &shellWindows)
{
    if (m_quitting || shellModal())
        return;
    if (!restartDesktopAvailable())
    {
        emit errorOccurred("This session started before Restart Desktop existed. Log out and back in to "
                           "use the new version.");
        return;
    }
    if (!noteOpenApplications(shellWindows))
    {
        emit errorOccurred("The desktop could not note its open applications, so it was not restarted.");
        return;
    }
    m_restartingDesktop = true;
    quitSession("Restart Desktop");
    if (!m_quitting)
    {
        m_restartingDesktop = false;
        QFile::remove(m_profile + "/reopen-after-restart.json");
    }
}
bool NativeManager::noteOpenApplications(const QStringList &shellWindows)
{
    // The applications with windows, by their desktop entries; ones without an entry can't be
    // started again and are only asked to close.
    QJsonArray applications;
    for (const auto id : m_state.applications_back_to_front)
    {
        const auto key = m_applicationIds.key(id);
        if (id == m_desktopApplication || key.isEmpty() || m_state.applications.at(id).windows_back_to_front.empty())
            continue;
        const auto entry = key.endsWith(".desktop") ? key : key + ".desktop";
        if (!m_catalog->applicationName(entry).isEmpty() && !applications.contains(entry))
            applications.append(entry);
    }
    QJsonArray shell;
    for (const auto &action : shellWindows)
        if (QRegularExpression("^[a-z][a-z-]{0,40}$").match(action).hasMatch())
            shell.append(action);
    QSaveFile file(m_profile + "/reopen-after-restart.json");
    return file.open(QIODevice::WriteOnly) &&
           file.write(QJsonDocument(QJsonObject{{"applications", applications}, {"shell", shell},
                                                {"written", QDateTime::currentSecsSinceEpoch()}})
                          .toJson()) >= 0 &&
           file.commit();
}
namespace
{
QJsonObject readSmallJson(const QString &path, qint64 limit)
{
    QFile file(path);
    if (QFileInfo(path).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > limit)
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}
// /proc/meminfo, in KiB.
qint64 memoryField(const QByteArray &name)
{
    QFile file("/proc/meminfo");
    if (!file.open(QIODevice::ReadOnly))
        return -1;
    for (const auto &line : file.readAll().split('\n'))
        if (line.startsWith(name + ':'))
            return line.mid(name.size() + 1).trimmed().split(' ').value(0).toLongLong();
    return -1;
}
qint64 gpuMemory(const char *field)
{
    qint64 most = -1;
    for (const auto &card : QDir("/sys/class/drm").entryList({"card[0-9]*"}, QDir::Dirs | QDir::System))
    {
        QFile file("/sys/class/drm/" + card + "/device/" + field);
        if (!card.contains('-') && file.open(QIODevice::ReadOnly))
            most = std::max(most, file.readAll().trimmed().toLongLong());
    }
    return most;
}
}
bool NativeManager::gameModeAvailable()
{
    return qEnvironmentVariable("PLATINUM_GAME_MODE") == QString::number(GameModeExit);
}
QVariantMap NativeManager::gameProfiles() const
{
    return readSmallJson(m_profile + "/game-profiles.json", 256 * 1024).toVariantMap();
}
QString NativeManager::saveGameProfile(const QString &id, const QVariantMap &profile)
{
    // The supervisor checks every setting again (scripts/game_mode.py) before it runs anything.
    static const QRegularExpression profileId("^[0-9a-f]{32}$");
    const auto name = profile.value("name").toString().trimmed();
    const auto kind = profile.value("kind").toString();
    if (name.isEmpty() || name.size() > 100 || !QStringList{"program", "steam", "wine"}.contains(kind) ||
        (!id.isEmpty() && !profileId.match(id).hasMatch()))
        return {};
    auto profiles = readSmallJson(m_profile + "/game-profiles.json", 256 * 1024);
    const auto key = id.isEmpty() ? QUuid::createUuid().toString(QUuid::Id128) : id;
    auto saved = QJsonObject::fromVariantMap(profile);
    saved["name"] = name;
    profiles[key] = saved;
    QSaveFile file(m_profile + "/game-profiles.json");
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(profiles).toJson()) < 0 || !file.commit())
        return {};
    return key;
}
bool NativeManager::deleteGameProfile(const QString &id)
{
    auto profiles = readSmallJson(m_profile + "/game-profiles.json", 256 * 1024);
    if (!profiles.contains(id))
        return false;
    profiles.remove(id);
    QSaveFile file(m_profile + "/game-profiles.json");
    return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(profiles).toJson()) >= 0 && file.commit();
}
void NativeManager::launchGameMode(const QString &id, const QStringList &shellWindows)
{
    // No ID: Game Mode opens on its library. An ID: it starts that hand-added game first.
    if (m_quitting || shellModal() || !gameModeAvailable() || (!id.isEmpty() && !gameProfiles().contains(id)))
        return;
    QJsonObject note{{"memAvailable", memoryField("MemAvailable")}, {"written", QDateTime::currentSecsSinceEpoch()}};
    if (!id.isEmpty())
        note["profile"] = id;
    QSaveFile request(m_profile + "/game-mode-request.json");
    if (!noteOpenApplications(shellWindows) || !request.open(QIODevice::WriteOnly) ||
        request.write(QJsonDocument(note).toJson()) < 0 ||
        !request.commit())
    {
        QFile::remove(m_profile + "/reopen-after-restart.json");
        emit errorOccurred("Game Mode could not note the open applications, so the game was not started.");
        return;
    }
    // As Restart Desktop: applications close (they may ask to save first), then the desktop exits.
    m_restartingDesktop = m_enteringGameMode = true;
    quitSession("Game Mode");
    if (!m_quitting)
    {
        m_restartingDesktop = m_enteringGameMode = false;
        QFile::remove(m_profile + "/reopen-after-restart.json");
        QFile::remove(m_profile + "/game-mode-request.json");
    }
}
QVariantMap NativeManager::gameModeResources() const
{
    // What this desktop and everything it started use (its session): what Game Mode frees.
    qint64 desktop = 0;
    const auto session = getsid(0);
    for (const auto &entry : QDir("/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        bool number = false;
        const auto pid = entry.toInt(&number);
        if (!number || getsid(pid) != session)
            continue;
        QFile rollup("/proc/" + entry + "/smaps_rollup");
        if (!rollup.open(QIODevice::ReadOnly))
            continue;
        for (const auto &line : rollup.readAll().split('\n'))
            if (line.startsWith("Pss:"))
                desktop += line.mid(4).trimmed().split(' ').value(0).toLongLong();
    }
    const auto mib = [](qint64 kib) { return kib < 0 ? QVariant() : QVariant(kib / 1024); };
    const auto bytes = [](qint64 value) { return value < 0 ? QVariant() : QVariant(value / (1024 * 1024)); };
    return {{"totalMiB", mib(memoryField("MemTotal"))}, {"availableMiB", mib(memoryField("MemAvailable"))},
            {"desktopMiB", mib(desktop)}, {"gpuMemoryMiB", bytes(gpuMemory("mem_info_vram_total"))},
            {"gpuSharedMiB", bytes(gpuMemory("mem_info_gtt_total"))}};
}
QVariantMap NativeManager::lastGame() const
{
    return readSmallJson(m_profile + "/game-mode-last.json", 64 * 1024).toVariantMap();
}
void NativeManager::reopenUpdatedPrograms()
{
    const auto app = m_applicationIds.value("org.platinumreality.AppStore");
    if (!app.value || !m_state.applications.contains(app))
        return;
    bool asked = false;
    for (auto *window : QList(m_windows))
        if (window->top && m_state.windows.contains(window->identity) &&
            m_state.windows.at(window->identity).application == app)
        {
            window->top->sendClose();
            asked = true;
        }
    if (!asked)
        return;
    queueClientFlush();
    auto *timer = new QTimer(this);
    timer->setInterval(200);
    connect(timer, &QTimer::timeout, this, [this, timer, app, tries = 0]() mutable {
        if (!m_state.applications.contains(app))
        {
            timer->stop();
            timer->deleteLater();
            launchAppStore();
        }
        else if (++tries >= 25)
        {
            timer->stop();
            timer->deleteLater();
        }
    });
    timer->start();
}
QVariantList NativeManager::favorites() const { return Favorites::list(m_profile); }
int NativeManager::addFavorites(const QStringList &paths) { return Favorites::add(m_profile, paths); }
QString NativeManager::favoritesFolder() const
{
    QDir().mkpath(Favorites::folder(m_profile));
    return Favorites::folder(m_profile);
}
QStringList NativeManager::personalStripIcons() const
{
    QStringList modules;
    for (const auto &icon : QDir(m_personalAssets + "/icons/control-strip").entryInfoList({"*.png"}, QDir::Files | QDir::Readable))
        modules << icon.completeBaseName();
    return modules;
}
QStringList NativeManager::personalControlPanelIcons() const
{
    QStringList panels;
    for (const auto &icon : QDir(m_personalAssets + "/icons/control-panels").entryInfoList({"*.png"}, QDir::Files | QDir::Readable))
        if (!icon.completeBaseName().endsWith("-16"))
            panels << icon.completeBaseName();
    return panels;
}
QUrl NativeManager::personalAsset(const QString &name) const
{
    const QFileInfo file(m_personalAssets + "/" + name);
    if (name.split('/').contains("..") || !file.isFile() || !file.isReadable())
        return {};
    return QUrl::fromLocalFile(file.absoluteFilePath());
}
QString NativeManager::launcherFolder()
{
    const auto folder = LauncherItems::folder(m_profile);
    QDir().mkpath(folder);
    if (!m_launcherWatcher)
    {
        m_launcherWatcher = new QFileSystemWatcher(this);
        connect(m_launcherWatcher, &QFileSystemWatcher::directoryChanged, this, &NativeManager::launcherItemsChanged);
    }
    if (!m_launcherWatcher->directories().contains(folder))
        m_launcherWatcher->addPath(folder);
    return folder;
}
QVariantList NativeManager::launcherItems()
{
    auto items = Aliases::list(launcherFolder());
    for (auto &item : items)
    {
        auto map = item.toMap();
        const auto target = map.value("target").toString();
        map.insert("application",
                   target.endsWith(".desktop", Qt::CaseInsensitive) ? m_catalog->applicationForFile(target) : QString());
        item = map;
    }
    return items;
}
int NativeManager::addToLauncher(const QStringList &paths)
{
    const auto added = Aliases::add(launcherFolder(), paths, LauncherItems::maximumCount);
    if (added)
        emit launcherItemsChanged();
    return added;
}
bool NativeManager::addApplicationToLauncher(const QString &id)
{
    const auto file = m_catalog->applicationFile(id);
    if (file.isEmpty())
        return false;
    launcherFolder();
    const auto added = LauncherItems::addApplication(m_profile, file, m_catalog->applicationName(id));
    if (added)
        emit launcherItemsChanged();
    return added;
}
void NativeManager::openLauncherItem(const QString &link)
{
    // Only an alias in the Launcher Items folder; what it opens is decided here, never by the alias.
    const QFileInfo alias(link);
    if (!alias.isSymLink() || QFileInfo(alias.absolutePath()).canonicalFilePath() !=
                                  QFileInfo(LauncherItems::folder(m_profile)).canonicalFilePath())
        return;
    if (!openItem(alias.symLinkTarget()))
        emit errorOccurred("The original item for “" + alias.fileName() + "” could not be found.");
}
bool NativeManager::openItem(const QString &path)
{
    const QFileInfo item(path);
    if (path.isEmpty() || !item.exists())
        return false;
    if (item.suffix().compare("desktop", Qt::CaseInsensitive) == 0)
    {
        if (!m_catalog->ready())
        {
            // Opened once the applications are read, so an application is never opened as a document.
            connect(m_catalog, &ApplicationCatalog::refreshed, this, [this, path] { openItem(path); },
                    Qt::SingleShotConnection);
            m_catalog->refresh();
            return true;
        }
        if (const auto application = m_catalog->applicationForFile(item.absoluteFilePath()); !application.isEmpty())
        {
            launchApplication(application);
            return true;
        }
    }
    if (item.isDir())
        launchFinder(item.absoluteFilePath());
    else
        requestOpenDocument(item.absoluteFilePath());
    return true;
}
QVariantList NativeManager::folderItems(const QString &path) const
{
    const FileOperations operations(m_workspace, FinderPlaces::trashFor(m_profile), FinderPlaces::volumes);
    if (!operations.readableDirectory(path))
        return {};
    auto entries = QDir(path).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Readable);
    std::sort(entries.begin(), entries.end(), [](const QFileInfo &a, const QFileInfo &b)
              { return QString::localeAwareCompare(a.fileName().toLower(), b.fileName().toLower()) < 0; });
    QVariantList items;
    for (const auto &entry : std::as_const(entries))
    {
        if (items.size() >= 2000)
            break;
        items << QVariantMap{{"name", entry.fileName()}, {"path", entry.absoluteFilePath()}, {"folder", entry.isDir()}};
    }
    return items;
}
QVariantMap NativeManager::itemPlace(const QString &path) const
{
    const QFileInfo item(path);
    // The disk is the drive it is on (a folder in a mounted-drives folder), else the home folder's disk.
    QString top = m_workspace, disk = FinderPlaces::diskName(m_profile);
    const auto absolute = QDir::cleanPath(item.absoluteFilePath());
    for (const auto &drives : std::as_const(FinderPlaces::volumes))
    {
        const auto base = QDir::cleanPath(drives) + '/';
        if (absolute.startsWith(base) && absolute.size() > base.size())
        {
            disk = absolute.mid(base.size()).section('/', 0, 0);
            top = base + disk;
        }
    }
    QVariantList folders;
    for (auto folder = item.isDir() ? QDir(absolute) : QFileInfo(absolute).dir(); folders.size() < 64;
         folder = QFileInfo(folder.absolutePath()).dir())
    {
        const auto at = QDir::cleanPath(folder.absolutePath());
        const bool reachedTop = at == QDir::cleanPath(top);
        folders << QVariantMap{{"name", reachedTop || folder.isRoot() ? disk : folder.dirName()}, {"path", at}};
        if (reachedTop || folder.isRoot() || !at.startsWith(QDir::cleanPath(top)))
            break;
    }
    return {{"name", item.fileName()}, {"disk", disk}, {"exists", item.exists()}, {"folders", folders}};
}
void NativeManager::noticeQtVersion()
{
    // The package pins the Qt series it was built for (packaging/arch/PKGBUILD.in). Within it a newer
    // Qt can still change what the desktop relies on: Qt 6.12.1 stopped typing in Firefox (update 52).
    const auto running = QString::fromLatin1(qVersion()), built = QStringLiteral(QT_VERSION_STR);
    if (running == built)
        return;
    qWarning("Qt %s is installed; this desktop was built with Qt %s", qUtf8Printable(running), qUtf8Printable(built));
    QFile noted(m_profile + "/qt-version-noticed");
    if (noted.open(QIODevice::ReadOnly) && QString::fromUtf8(noted.read(64)).trimmed() == running)
        return;
    noted.close();
    QSaveFile note(m_profile + "/qt-version-noticed");
    if (note.open(QIODevice::WriteOnly) && note.write(running.toUtf8()) >= 0)
        note.commit();
    emit errorOccurred(QString("Qt %1 was installed after this Platinum Dreams was made for Qt %2. If typing, "
                               "copying or windows misbehave, check Software Update for a newer Platinum Dreams.")
                           .arg(running, built));
}
void NativeManager::startStartupItems()
{
    // Once per login: the supervisor's folder for this login keeps the note, so a new desktop
    // after Restart Desktop starts nothing again. Without a supervisor (a preview), nothing starts.
    const auto control = qEnvironmentVariable("PLATINUM_SESSION_CONTROL");
    if (!m_compositor || control.isEmpty())
        return;
    QFile note(QFileInfo(control).absolutePath() + "/startup-items-started");
    if (note.exists() || !note.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return;
    note.close();
    const auto environment = nativeApplicationEnvironment(
        QProcessEnvironment::systemEnvironment(), QString::fromUtf8(m_compositor->socketName()), m_profile,
        QCoreApplication::applicationDirPath() + "/plugins");
    const auto started = m_startupItems->startAll(
        [this, &environment](const QString &file, const QString &id)
        {
            const auto entry = frankenstein::applications::readDesktopEntry(file, id, environment);
            const auto plan = frankenstein::applications::planLaunch(entry, {}, m_workspace, environment);
            if (!plan)
            {
                qWarning("Startup item %s not started: %s", qUtf8Printable(id), qUtf8Printable(plan.error));
                return false;
            }
            return launch(plan.program, plan.arguments, plan.workingDirectory, plan.existingApplicationSettings);
        });
    qInfo("Startup items started: %s", qUtf8Printable(started.isEmpty() ? QString("none") : started.join(", ")));
}
void NativeManager::reopenAfterRestart()
{
    QFile file(m_profile + "/reopen-after-restart.json");
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024)
        return;
    const auto saved = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    file.remove();
    // Only a restart that just happened; a stale note from an interrupted one is ignored.
    const auto age = QDateTime::currentSecsSinceEpoch() - saved.value("written").toInteger();
    if (age < 0 || age > 300)
        return;
    for (const auto &value : saved.value("applications").toArray())
        if (value.isString() && !m_catalog->applicationName(value.toString()).isEmpty())
            launchApplication(value.toString(), {}, false);
    QStringList shell;
    for (const auto &value : saved.value("shell").toArray())
        if (value.isString())
            shell.append(value.toString());
    if (!shell.isEmpty())
        emit reopenShellWindows(shell);
}
bool NativeManager::powerAvailable() const
{
    return m_power->available() && m_sessionControl->available();
}
void NativeManager::sleepComputer()
{
    if (!powerAvailable() || shellModal() || m_quitting || m_power->busy())
        return;
    m_pendingPower = PowerControl::Action::Sleep;
    m_power->request(PowerControl::Action::Sleep);
}
void NativeManager::lockScreen()
{
    if (powerAvailable() && !m_quitting)
        m_power->lockSession();
}
void NativeManager::restartComputer()
{
    if (!powerAvailable() || m_quitting || m_power->busy())
        return;
    m_pendingPower = PowerControl::Action::Restart;
    quitSession("Restart");
    if (!m_quitting)
        m_pendingPower.reset();
}
void NativeManager::shutDownComputer()
{
    if (!powerAvailable() || m_quitting || m_power->busy())
        return;
    m_pendingPower = PowerControl::Action::ShutDown;
    quitSession("Shut Down");
    if (!m_quitting)
        m_pendingPower.reset();
}
void NativeManager::rememberRecentApplication(const QString &id)
{
    // Apple Menu Options ▸ Remember recently used items, off: nothing new is remembered.
    if (!m_appearance->appleMenu().value("rememberRecent").toBool())
        return;
    auto name = m_catalog->applicationName(id);
    if (name.isEmpty())
        name = QString(id).remove(".desktop").section('.', -1);
    m_recentApplications.erase(
        std::remove_if(m_recentApplications.begin(), m_recentApplications.end(),
                       [&](const QVariant &entry) { return entry.toMap().value("id") == id; }),
        m_recentApplications.end());
    m_recentApplications.prepend(QVariantMap{{"id", id}, {"name", name}});
    // As many as Apple Menu Options says to remember (the menu shows that many).
    while (m_recentApplications.size() > m_appearance->appleMenu().value("recentApplications").toInt())
        m_recentApplications.removeLast();
    QJsonArray array;
    for (const auto &entry : m_recentApplications)
        array.push_back(QJsonObject::fromVariantMap(entry.toMap()));
    QSaveFile file(m_profile + "/recent-applications.json");
    if (file.open(QIODevice::WriteOnly))
    {
        file.write(QJsonDocument(array).toJson(QJsonDocument::Compact));
        file.commit();
    }
    emit recentApplicationsChanged();
}
QVariantList NativeManager::recentDocuments()
{
    recentDocumentsFolder();
    return RecentDocuments::list(m_profile);
}
QString NativeManager::recentDocumentsFolder()
{
    const auto folder = RecentDocuments::folder(m_profile);
    QDir().mkpath(folder);
    if (!m_recentDocumentsWatcher)
    {
        m_recentDocumentsWatcher = new QFileSystemWatcher(this);
        connect(m_recentDocumentsWatcher, &QFileSystemWatcher::directoryChanged, this, &NativeManager::recentDocumentsChanged);
    }
    if (!m_recentDocumentsWatcher->directories().contains(folder))
        m_recentDocumentsWatcher->addPath(folder);
    return folder;
}
void NativeManager::rememberRecentDocument(const QString &path)
{
    if (m_appearance->appleMenu().value("rememberRecent").toBool() &&
        RecentDocuments::remember(m_profile, path, m_appearance->appleMenu().value("recentDocuments").toInt()))
        emit recentDocumentsChanged();
}
bool NativeManager::clearRecentDocuments()
{
    if (!RecentDocuments::clear(m_profile))
    {
        emit errorOccurred("The recent document history could not be cleared.");
        return false;
    }
    emit recentDocumentsChanged();
    return true;
}
QVariantList NativeManager::windowMenu() const
{
    QVariantList result;
    if (!m_state.active.application)
        return result;
    QList<ManagedWindow *> windows;
    for (auto *window : m_windows)
    {
        const auto state = m_state.windows.find(window->identity);
        if (state != m_state.windows.end() && state->second.application == *m_state.active.application)
            windows.push_back(window);
    }
    std::sort(windows.begin(), windows.end(), [](auto *a, auto *b)
              { return QString::localeAwareCompare(a->title(), b->title()) < 0; });
    for (auto *window : windows)
        result.push_back(QVariantMap{{"id", window->id()},
                                     {"title", window->title().isEmpty() ? "Untitled" : window->title()},
                                     {"output", windowMonitor(window->identity)},
                                     {"active", window->active()},
                                     {"collapsed", window->collapsed()}});
    return result;
}
bool NativeManager::takeWelcome()
{
    // The installer writes $XDG_CONFIG_HOME/platinum-reality/welcome-pending for the account it
    // creates. Removing it is what makes the welcome happen only once.
    auto config = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (!QDir::isAbsolutePath(config))
        config = QDir::home().filePath(".config");
    return QFile::remove(config + "/platinum-reality/welcome-pending");
}

QVariantMap NativeManager::computerInformation() const
{
    QList<ComputerApplication> applications;
    for (auto id : m_state.applications_back_to_front) {
        ComputerApplication app{id.value,m_applicationNames.value(id.value),{}};
        // As in 9.2.2, the Finder is part of the system's row: the desktop with its Finder windows.
        if (id == m_desktopApplication) {
            app.name = "Platinum Dreams";
            app.system = true;
            app.processes.append(QCoreApplication::applicationPid());
        }
        for (auto *window : m_windows) {
            const auto state = m_state.windows.find(window->identity);
            if (state == m_state.windows.end() || state->second.application != id) continue;
            // The X11 bridge owns the Wayland connection, not the X11 program's
            // memory. Do not present bridge RSS as an application's measurement.
            if (window->viaX11Bridge || !window->xdg) { app.processes.append(0); continue; }
            const auto pid = liveSurfaceClientPid(window->xdg->surface());
            if (!app.processes.contains(pid)) app.processes.append(pid);
        }
        applications.append(app);
    }
    std::sort(applications.begin(),applications.end(),[](const auto &a,const auto &b){
        if (a.system != b.system) return b.system;
        return QString::localeAwareCompare(a.name,b.name)<0;
    });
    return ::computerInformation(applications);
}

QString NativeManager::aboutThisComputer() const
{
    QString memory = "Unknown";
    QFile meminfo("/proc/meminfo");
    // /proc files report a size of 0, so QFile::atEnd() is true before anything is read: read it whole.
    if (meminfo.open(QIODevice::ReadOnly))
        for (const auto &raw : meminfo.read(64 * 1024).split('\n'))
        {
            const auto line = raw.simplified();
            if (line.startsWith("MemTotal:"))
            {
                if (const auto kilobytes = line.split(' ').value(1).toLongLong(); kilobytes > 0)
                    memory = QLocale::system().formattedDataSize(kilobytes * 1024, 1,
                                                                 QLocale::DataSizeTraditionalFormat);
                break;
            }
        }
    return QString("Platinum Dreams\n\nSystem: %1\nKernel: %2 %3\nBuilt-in Memory: %4\n\n"
                   "An original desktop inspired by Mac OS 9. No Apple software or artwork is used.")
        .arg(QSysInfo::prettyProductName(), QSysInfo::kernelType(), QSysInfo::kernelVersion(), memory);
}
QVariantMap NativeManager::snapshot() const
{
    QVariantList windows;
    for (auto *w : m_windows)
    {
        if (!m_state.windows.contains(w->identity))
            continue;
        windows.push_back(
            QVariantMap{{"id", w->id()},
                        {"surfaceId", w->xdg && w->xdg->surface() && w->xdg->surface()->resource()
                                          ? wl_resource_get_id(w->xdg->surface()->resource())
                                          : 0},
                        {"title", w->title()},
                        {"x", w->x()},
                        {"y", w->y()},
                        {"width", w->width()},
                        {"height", w->height()},
                        {"modal", w->modal()},
                        {"canResize", w->canResize()},
                        {"canZoom", w->canZoom()},
                        {"hasCloseBox", w->hasCloseBox()},
                        {"serverDecorated", w->serverDecorated()},
                        {"fullScreen", w->fullScreen},
                        {"classicBrowserFrame", w->classicBrowserFrame},
                        {"viaX11Bridge", w->viaX11Bridge},
                        {"authentication", w->authentication},
                        {"layer", w->z},
                        {"collapsed", w->collapsed()},
                        {"shadeAnimating", w->shadeInMotion},
                        {"visible", w->shown()},
                        {"workspace", m_state.windows.contains(w->identity)
                                          ? int(m_state.windows.at(w->identity).workspace) : 0},
                        {"active", w->active()}});
    }
    return {{"revision", qulonglong(m_state.revision)},
            {"activeApplication", activeApplication()},
            {"shownWorkspace", shownWorkspace()},
            {"desktopActive", desktopActive()},
            {"shellModal", shellModal()},
            {"desktopBusy", m_desktopItems->busy()},
            {"dropReceiverReady", m_dropSurface && m_dropSurface->hasContent()},
            {"nativeDragging", m_nativeDragging},
            {"menuTracking", bool(m_state.menu)},
            {"wallet", QVariantMap{{"requested", m_walletRequested},
                                   {"pending", m_wallet && m_wallet->pending()},
                                   {"ready", m_wallet && m_wallet->ready()},
                                   {"error", m_wallet ? m_wallet->error() :
                                        m_walletRequested ? qEnvironmentVariable("PLATINUM_WALLET_ERROR") : QString()}}},
            {"x11", QVariantMap{{"state", m_x11 ? m_x11->state() : "disabled"},
                                 {"display", m_x11 ? m_x11->display() : QString()}}},
            {"windows", windows}};
}
