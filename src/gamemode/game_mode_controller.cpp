#include "game_mode_controller.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QWindow>
#include <csignal>
#include <unistd.h>

namespace
{
const QString SettingsFile = QStringLiteral("game-mode-settings.json");
constexpr qint64 GoneGraceMs = 4000;  // a game's window may close between its launcher and the game

QString steamProgram()
{
    return QStandardPaths::findExecutable(QStringLiteral("steam"));
}

bool userManager()
{
    // The person's systemd --user: games run in a scope named so Gamescope knows their app ID.
    const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    return !runtime.isEmpty() && QFile::exists(QString::fromLocal8Bit(runtime) + "/systemd/private") &&
           !QStandardPaths::findExecutable(QStringLiteral("systemd-run")).isEmpty();
}

GamescopeControl::Filter filterFor(const QString &upscaler)
{
    if (upscaler == "fsr")
        return GamescopeControl::Fsr;
    if (upscaler == "nis")
        return GamescopeControl::Nis;
    if (upscaler == "pixel")
        return GamescopeControl::Pixel;
    return GamescopeControl::Linear;
}
}

GameModeController::GameModeController(Options options, QObject *parent)
    : QObject(parent), m_options(std::move(options))
{
    QFile saved(QDir(m_options.profileDirectory).filePath(SettingsFile));
    if (saved.size() < 1024 * 1024 && saved.open(QIODevice::ReadOnly))
        m_saved = QJsonDocument::fromJson(saved.readAll()).object();

    connect(&m_poll, &QTimer::timeout, this, &GameModeController::poll);
    m_poll.start(500);
    m_gamescope.setFocusOrder({LauncherAppId});

    if (!m_options.controlSocket.isEmpty())
    {
        // The session supervisor's Command-Option-Escape (Sway keeps it even while a game holds
        // the keyboard) opens the quick menu through this.
        QLocalServer::removeServer(m_options.controlSocket);
        m_server = new QLocalServer(this);
        m_server->setSocketOptions(QLocalServer::UserAccessOption);
        if (!m_server->listen(m_options.controlSocket))
            qWarning("Game Mode: no control socket: %s", qPrintable(m_server->errorString()));
        connect(m_server, &QLocalServer::newConnection, this, [this] {
            while (QLocalSocket *socket = m_server->nextPendingConnection())
            {
                connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QLocalSocket::readyRead, socket, [this, socket] {
                    while (socket->canReadLine())
                    {
                        readCommand(QString::fromUtf8(socket->readLine()).trimmed());
                        socket->write("ok\n");
                    }
                });
            }
        });
    }

    // A Steam left running by the desktop would take the games we ask Steam for, and show them
    // nowhere (the desktop's X11 bridge is gone): Steam must run inside this Gamescope.
    if (m_options.closeSteam &&
        !runText(QStringLiteral("pgrep"), {"-u", QString::number(getuid()), "-x", "steam"}).isEmpty())
    {
        if (const QString steam = steamProgram(); !steam.isEmpty())
            QProcess::execute(steam, {"-shutdown"});
    }
    readSystem();
    refresh();
}

GameModeController::~GameModeController()
{
    if (m_server)
        m_server->close();
}

QString GameModeController::runText(const QString &program, const QStringList &arguments, int timeoutMs)
{
    if (QStandardPaths::findExecutable(program).isEmpty() && !QFileInfo(program).isExecutable())
        return {};
    QProcess process;
    process.start(program, arguments);
    if (!process.waitForFinished(timeoutMs))
    {
        process.kill();
        process.waitForFinished(1000);
        return {};
    }
    return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
}

void GameModeController::readCommand(const QString &line)
{
    if (line == "menu")
        setQuickMenuOpen(!m_quickMenuOpen);
    else if (line == "quit-game")
        quitGame();
    else if (line == "return")
        returnToDesktop();
    else if (line.startsWith("play "))
        play(line.mid(5));
}

void GameModeController::refresh()
{
    if (m_scanner)
        return;
    m_scanner = new QProcess(this);
    QStringList arguments{"-B", m_options.libraryScript, "scan"};
    if (!m_options.profileDirectory.isEmpty())
        arguments << "--profile" << m_options.profileDirectory;
    connect(m_scanner, &QProcess::finished, this, [this] {
        const QJsonObject result = QJsonDocument::fromJson(m_scanner->readAllStandardOutput()).object();
        m_scanner->deleteLater();
        m_scanner = nullptr;
        m_games = result.value("games").toArray().toVariantList();
        m_problems.clear();
        for (const QJsonValue &problem : result.value("problems").toArray())
            m_problems << problem.toString();
        if (result.isEmpty())
            m_problems << tr("The game library could not be read.");
        emit gamesChanged();
        if (!m_options.start.isEmpty())
            play(std::exchange(m_options.start, QString()));
    });
    m_scanner->start(m_options.python, arguments);
    emit gamesChanged();
}

QVariantMap GameModeController::entry(const QString &id) const
{
    for (const QVariant &game : m_games)
        if (game.toMap().value("id").toString() == id)
            return game.toMap();
    return {};
}

QVariantMap GameModeController::defaults(const QVariantMap &) const
{
    return {{"fps", 0}, {"upscaler", "off"}, {"render", ""}, {"performance", true}};
}

QVariantMap GameModeController::settings(const QString &id) const
{
    // The game that's playing: what it was started with, and what the quick menu changed since.
    if (!id.isEmpty() && id == m_current.value("id").toString())
        return m_currentSettings;
    QVariantMap result = defaults(entry(id));
    const QVariantMap saved = m_saved.value(id).toObject().toVariantMap();
    for (auto it = saved.cbegin(); it != saved.cend(); ++it)
        if (result.contains(it.key()))
            result.insert(it.key(), it.value());
    return result;
}

void GameModeController::setSetting(const QString &id, const QString &key, const QVariant &value)
{
    static const QStringList keys{"fps", "upscaler", "render", "performance"};
    if (id.isEmpty() || !keys.contains(key))
        return;
    QJsonObject game = m_saved.value(id).toObject();
    game.insert(key, QJsonValue::fromVariant(value));
    m_saved.insert(id, game);
    QSaveFile file(QDir(m_options.profileDirectory).filePath(SettingsFile));
    if (file.open(QIODevice::WriteOnly))
    {
        file.write(QJsonDocument(m_saved).toJson());
        file.commit();
    }
    if (m_current.value("id").toString() == id)
    {
        m_currentSettings.insert(key, value);
        applySettings(m_currentSettings);
    }
}

void GameModeController::applySettings(const QVariantMap &settings)
{
    m_gamescope.setFrameLimit(settings.value("fps").toUInt());
    m_gamescope.setScaling(filterFor(settings.value("upscaler").toString()));
    const auto size = QRegularExpression(QStringLiteral("^([1-9][0-9]{2,3})x([1-9][0-9]{2,3})$"))
                          .match(settings.value("render").toString());
    m_gamescope.setGameResolution(size.hasMatch() ? size.captured(1).toUInt() : 0,
                                  size.hasMatch() ? size.captured(2).toUInt() : 0);
    const bool performance = settings.value("performance").toBool();
    if (performance && m_powerProfiles.contains("performance") && m_powerProfile != "performance")
    {
        if (m_powerBeforeGame.isEmpty())
            m_powerBeforeGame = m_powerProfile;
        setPowerProfile(QStringLiteral("performance"));
    }
    else if (!performance && !m_powerBeforeGame.isEmpty())
    {
        setPowerProfile(std::exchange(m_powerBeforeGame, QString()));
    }
}

void GameModeController::setState(const QString &state, const QString &message)
{
    m_state = state;
    m_message = message;
    emit stateChanged();
}

void GameModeController::play(const QString &id)
{
    if (m_state != "library")
        return;
    const QVariantMap game = entry(id);
    if (game.isEmpty())
    {
        setState("library", tr("That game is no longer installed."));
        return;
    }
    const QVariantMap launch = game.value("launch").toMap();
    m_current = game;
    m_appId = game.value("appId").toUInt();
    m_currentSettings = settings(id);
    m_seenWindow = false;
    m_sinceStart.restart();
    m_goneFor.invalidate();

    const QString kind = launch.value("kind").toString();
    bool started = false;
    if (kind == "steam")
    {
        startSteamGame(launch.value("gameId").toString());
        started = true;
    }
    else if (kind == "command")
    {
        started = startCommand(launch.value("argv").toStringList(), {});
    }
    else if (kind == "profile")
    {
        // A hand-added game: game_mode.py turns its profile into a command (the desktop's rules).
        const QString key = launch.value("profile").toString();
        const QJsonObject result = QJsonDocument::fromJson(
            runText(m_options.python, {"-B", m_options.gameModeScript, "command", "--profile",
                                       m_options.profileDirectory, key}, 10000).toUtf8()).object();
        if (result.contains("error") || result.isEmpty())
        {
            m_current.clear();
            setState("library", result.value("error").toString(tr("That game could not be started.")));
            return;
        }
        // The profile's own settings are the defaults until the quick menu changes them.
        if (!m_saved.contains(id))
        {
            const QVariantMap profile = result.value("settings").toObject().toVariantMap();
            for (auto it = profile.cbegin(); it != profile.cend(); ++it)
                m_currentSettings.insert(it.key(), it.value());
        }
        if (!result.value("steam").isNull())
        {
            startSteamGame(result.value("steam").toString());
            started = true;
        }
        else
        {
            started = startCommand(result.value("argv").toVariant().toStringList(),
                                   result.value("env").toObject().toVariantMap());
        }
    }
    if (!started)
    {
        m_current.clear();
        setState("library", tr("%1 could not be started.").arg(game.value("name").toString()));
        return;
    }
    applySettings(m_currentSettings);
    // The game in front as soon as it has a window; until then, the launcher says it's starting.
    m_gamescope.setFocusOrder(m_unit.isEmpty() && m_steamGameId.isEmpty() ? QList<uint32_t>{m_appId, 0, LauncherAppId}
                                                                          : QList<uint32_t>{m_appId, LauncherAppId});
    setState("starting");
}

void GameModeController::startSteamGame(const QString &gameId)
{
    m_steamGameId = gameId;
    const QString steam = steamProgram();
    const QString url = QStringLiteral("steam://rungameid/") + gameId;
    if (!m_steamStarted && userManager())
    {
        // Steam's own scope: the quick menu pauses a Steam game by freezing it (with Steam).
        QProcess::startDetached(QStringLiteral("systemd-run"),
                                {"--user", "--scope", "--quiet", "--collect", "--unit",
                                 QStringLiteral("platinum-game-mode-steam-%1").arg(getpid()), "--", steam, "-silent", url});
    }
    else
    {
        QProcess::startDetached(steam, {m_steamStarted ? url : QStringLiteral("-silent"), url});
    }
    m_steamStarted = true;
}

bool GameModeController::startCommand(const QStringList &argv, const QVariantMap &environment)
{
    if (argv.isEmpty())
        return false;
    m_process = new QProcess(this);
    QProcessEnvironment processEnvironment = QProcessEnvironment::systemEnvironment();
    for (auto it = environment.cbegin(); it != environment.cend(); ++it)
        processEnvironment.insert(it.key(), it.value().toString());
    m_process->setProcessEnvironment(processEnvironment);
    m_process->setProcessChannelMode(QProcess::ForwardedChannels);
    if (userManager())
    {
        // Gamescope reads a game's app ID from a scope named app-steam-app<ID>-<n>.scope.
        m_unit = QStringLiteral("app-steam-app%1-%2").arg(m_appId).arg(getpid() * 100 + (++m_counter % 100));
        m_process->start(QStringLiteral("systemd-run"),
                         QStringList{"--user", "--scope", "--quiet", "--collect", "--unit", m_unit, "--"} + argv);
    }
    else
    {
        m_unit.clear();
        m_process->start(argv.first(), argv.mid(1));
    }
    if (!m_process->waitForStarted(5000))
    {
        m_process->deleteLater();
        m_unit.clear();
        return false;
    }
    m_cgroup.clear();
    return true;
}

QList<int> GameModeController::steamGameProcesses() const
{
    // Steam starts each game under its reaper, "reaper SteamLaunch AppId=<id> -- …".
    QList<int> result;
    if (m_steamGameId.isEmpty())
        return result;
    const quint64 gameId = m_steamGameId.toULongLong();
    const quint64 appId = gameId > 0xFFFFFFFFull ? (gameId >> 32) : gameId;
    const QByteArray wanted = "AppId=" + QByteArray::number(appId);
    const QStringList pids = QDir(QStringLiteral("/proc")).entryList({"[0-9]*"}, QDir::Dirs);
    for (const QString &pid : pids)
    {
        QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(pid));
        if (!cmdline.open(QIODevice::ReadOnly))
            continue;
        const QList<QByteArray> words = cmdline.read(8192).split('\0');
        if (!words.isEmpty() && words.first().endsWith("reaper") && words.contains(wanted))
            result << pid.toInt();
    }
    return result;
}

void GameModeController::poll()
{
    if (m_state != "starting" && m_state != "playing" && m_state != "stopping")
        return;
    // A game that ignores being asked to quit (and outlives the scope's stop) is left behind.
    if (m_state == "stopping" && m_sinceStop.isValid() && m_sinceStop.elapsed() > 10000)
    {
        endGame();
        return;
    }
    const bool hasWindow = m_gamescope.available() ? m_gamescope.focusableApps().contains(m_appId) : false;
    bool running;
    if (!m_steamGameId.isEmpty())
        running = !steamGameProcesses().isEmpty();
    else if (!m_unit.isEmpty())
        running = (m_process && m_process->state() != QProcess::NotRunning) ||
                  runText(QStringLiteral("systemctl"), {"--user", "is-active", m_unit + ".scope"}) == "active";
    else
        running = m_process && m_process->state() != QProcess::NotRunning;

    if (hasWindow && !m_seenWindow)
    {
        m_seenWindow = true;
        setState("playing");
    }
    // Steam takes a while to start a game, and shows nothing of its own until then.
    const bool startingSteam = !m_steamGameId.isEmpty() && !m_seenWindow && m_sinceStart.elapsed() < 90000;
    if (running || hasWindow || startingSteam)
    {
        m_goneFor.invalidate();
        return;
    }
    if (!m_goneFor.isValid())
        m_goneFor.start();
    else if (m_goneFor.elapsed() > GoneGraceMs)
        endGame(m_seenWindow ? QString() : tr("%1 closed before it showed a window.").arg(m_current.value("name").toString()));
}

void GameModeController::endGame(const QString &message)
{
    freeze(false);
    if (!m_unit.isEmpty())
        QProcess::execute(QStringLiteral("systemctl"), {"--user", "stop", m_unit + ".scope"});
    if (m_process)
        m_process->deleteLater();
    m_unit.clear();
    m_steamGameId.clear();
    m_current.clear();
    m_appId = 0;
    setQuickMenuOpen(false);
    m_gamescope.setFocusOrder({LauncherAppId});
    m_gamescope.setFrameLimit(0);
    m_gamescope.setGameResolution(0, 0);
    if (!m_powerBeforeGame.isEmpty())
        setPowerProfile(std::exchange(m_powerBeforeGame, QString()));
    setState("library", message);
    refresh();  // the last-played order changed
}

void GameModeController::quitGame()
{
    if (m_state == "library")
        return;
    freeze(false);
    if (!m_unit.isEmpty())
    {
        const QString scope = m_unit + ".scope";
        QProcess::execute(QStringLiteral("systemctl"), {"--user", "kill", "--signal=SIGTERM", scope});
        // Wrappers under Proton can ignore being asked (GTA VI's, 2026-12-30): five seconds, then not asked.
        QTimer::singleShot(5000, this, [this, scope] {
            if (m_state == "stopping" && m_unit + ".scope" == scope)
                QProcess::execute(QStringLiteral("systemctl"), {"--user", "kill", "--signal=SIGKILL", scope});
        });
    }
    else if (!m_steamGameId.isEmpty())
    {
        // Every process under the game's reaper: Steam itself keeps running.
        const QList<int> reapers = steamGameProcesses();
        QHash<int, QList<int>> children;
        for (const QString &pid : QDir(QStringLiteral("/proc")).entryList({"[0-9]*"}, QDir::Dirs))
        {
            QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
            if (!stat.open(QIODevice::ReadOnly))
                continue;
            const QByteArray line = stat.readAll();
            const QList<QByteArray> fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
            if (fields.size() > 1)
                children[fields.at(1).toInt()] << pid.toInt();
        }
        QList<int> tree = reapers;
        for (int i = 0; i < tree.size(); ++i)
            tree += children.value(tree.at(i));
        for (int pid : std::as_const(tree))
            ::kill(pid, SIGTERM);
        QTimer::singleShot(5000, this, [tree] {
            for (int pid : tree)
                ::kill(pid, SIGKILL);
        });
    }
    else if (m_process)
    {
        m_process->terminate();
        QTimer::singleShot(5000, m_process, [process = m_process.data()] { process->kill(); });
    }
    setQuickMenuOpen(false);
    m_sinceStop.start();
    setState("stopping");
}

void GameModeController::showSteam()
{
    // Steam's own windows (an update, a Proton download, a sign-in) have no app ID.
    if (m_state == "starting")
        m_gamescope.setFocusOrder({m_appId, 0, LauncherAppId});
}

void GameModeController::stopSteam()
{
    if (!m_steamStarted)
        return;
    if (const QString steam = steamProgram(); !steam.isEmpty())
        QProcess::execute(steam, {"-shutdown"});
    if (userManager())
        QProcess::execute(QStringLiteral("systemctl"),
                          {"--user", "stop", QStringLiteral("platinum-game-mode-steam-%1.scope").arg(getpid())});
    m_steamStarted = false;
}

void GameModeController::returnToDesktop()
{
    if (m_state != "library")
    {
        quitGame();
        // Give the game its five seconds, then leave even if it's still closing.
        QTimer::singleShot(5500, this, [this] {
            endGame();
            returnToDesktop();
        });
        return;
    }
    setState("leaving");
    stopSteam();
    if (!m_powerBeforeGame.isEmpty())
        setPowerProfile(std::exchange(m_powerBeforeGame, QString()));
    // The session reads this beside the control socket: leaving was asked for, so Gamescope dying on
    // its way out (NVIDIA's driver, 2026-12-31) is not a crash of the game.
    if (!m_options.controlSocket.isEmpty())
    {
        QFile leaving(m_options.controlSocket + ".leaving");
        if (leaving.open(QIODevice::WriteOnly | QIODevice::Truncate))
            leaving.write("1\n");
    }
    emit finished(0);
}

void GameModeController::freeze(bool frozen)
{
    if (frozen == m_frozen)
        return;
    QString unit = m_unit;
    if (unit.isEmpty() && !m_steamGameId.isEmpty() && m_steamStarted)
        unit = QStringLiteral("platinum-game-mode-steam-%1").arg(getpid());
    if (unit.isEmpty() || !userManager())
        return;
    QProcess::execute(QStringLiteral("systemctl"), {"--user", frozen ? "freeze" : "thaw", unit + ".scope"});
    m_frozen = frozen;
}

void GameModeController::registerWindows(QWindow *launcher, QWindow *quickMenu)
{
    m_launcherWindow = launcher;
    m_quickMenuWindow = quickMenu;
    m_gamescope.setWindowAppId(launcher, LauncherAppId);
    m_gamescope.setOverlay(quickMenu, false);
}

void GameModeController::setQuickMenuOpen(bool open)
{
    if (open == m_quickMenuOpen)
        return;
    m_quickMenuOpen = open;
    if (open)
        readSystem();
    // The game's controls would otherwise move it while the quick menu is in use: it waits.
    freeze(open && (m_state == "playing" || m_state == "starting"));
    m_gamescope.setOverlay(m_quickMenuWindow, open);
    emit quickMenuChanged();
}

void GameModeController::readSystem()
{
    // Volume: "Volume: 0.45 [MUTED]".
    const QString volume = runText(QStringLiteral("wpctl"), {"get-volume", "@DEFAULT_AUDIO_SINK@"});
    const auto level = QRegularExpression(QStringLiteral("Volume: ([0-9.]+)")).match(volume);
    m_volume = level.hasMatch() ? qRound(level.captured(1).toDouble() * 100) : -1;

    m_backlight.clear();
    m_brightness = -1;
    const QStringList lights = QDir(QStringLiteral("/sys/class/backlight")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    if (!lights.isEmpty())
    {
        m_backlight = lights.first();
        const QString base = QStringLiteral("/sys/class/backlight/") + m_backlight;
        QFile now(base + "/brightness"), max(base + "/max_brightness");
        if (now.open(QIODevice::ReadOnly) && max.open(QIODevice::ReadOnly))
        {
            const int top = max.readAll().trimmed().toInt();
            if (top > 0)
                m_brightness = qRound(now.readAll().trimmed().toInt() * 100.0 / top);
        }
    }

    m_powerProfile = runText(QStringLiteral("powerprofilesctl"), {"get"});
    m_powerProfiles.clear();
    const QString list = runText(QStringLiteral("powerprofilesctl"), {"list"});
    for (const QString &line : list.split('\n'))
    {
        // "  performance:", and the active one "* balanced:".
        const auto name = QRegularExpression(QStringLiteral("^\\*?\\s*([a-z-]+):$")).match(line.trimmed());
        if (name.hasMatch())
            m_powerProfiles << name.captured(1);
    }
    emit systemChanged();
}

void GameModeController::setVolume(int percent)
{
    percent = qBound(0, percent, 100);
    QProcess::startDetached(QStringLiteral("wpctl"),
                            {"set-volume", "@DEFAULT_AUDIO_SINK@", QString::number(percent / 100.0, 'f', 2)});
    m_volume = percent;
    emit systemChanged();
}

void GameModeController::setBrightness(int percent)
{
    if (m_backlight.isEmpty())
        return;
    percent = qBound(5, percent, 100);  // never all the way dark: there'd be no way to see the menu
    QFile max(QStringLiteral("/sys/class/backlight/%1/max_brightness").arg(m_backlight));
    if (!max.open(QIODevice::ReadOnly))
        return;
    const int top = max.readAll().trimmed().toInt();
    // logind lets the person on the seat set their own screen's backlight, without root.
    QDBusMessage call = QDBusMessage::createMethodCall(
        "org.freedesktop.login1", "/org/freedesktop/login1/session/auto", "org.freedesktop.login1.Session",
        "SetBrightness");
    call << QStringLiteral("backlight") << m_backlight << uint(qRound(top * percent / 100.0));
    QDBusConnection::systemBus().asyncCall(call);
    m_brightness = percent;
    emit systemChanged();
}

QVariantList GameModeController::powerChoices() const
{
    static const QHash<QString, QString> names{{"performance", tr("Performance")}, {"balanced", tr("Balanced")},
                                               {"power-saver", tr("Battery Saver")}};
    QVariantList result;
    for (const QString &profile : m_powerProfiles)
        result << QVariantMap{{"text", names.value(profile, profile)}, {"value", profile}};
    return result;
}

void GameModeController::setPowerProfile(const QString &profile)
{
    if (!m_powerProfiles.contains(profile))
        return;
    QProcess::execute(QStringLiteral("powerprofilesctl"), {"set", profile});
    m_powerProfile = profile;
    emit systemChanged();
}

void GameModeController::sleep()
{
    setQuickMenuOpen(false);
    // The session's lock comes on before the computer sleeps (swayidle's before-sleep).
    QProcess::startDetached(QStringLiteral("systemctl"), {"suspend"});
}
