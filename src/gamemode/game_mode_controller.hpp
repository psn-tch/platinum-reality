#pragma once
// Game Mode's launcher (docs/game-mode.md): the library, starting and ending games, pausing
// them under the quick menu, and the settings the quick menu changes. It runs inside one
// Gamescope (--steam) for the whole of Game Mode; leaving it ends Gamescope, and the session
// supervisor brings the desktop back.
#include "../appearance/interface_font.hpp"
#include "controller_input.hpp"
#include "gamescope_control.hpp"
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

class QLocalServer;
class QWindow;

class GameModeController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList games READ games NOTIFY gamesChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY gamesChanged)
    Q_PROPERTY(QStringList problems READ problems NOTIFY gamesChanged)
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(QVariantMap current READ current NOTIFY stateChanged)
    Q_PROPERTY(QString message READ message NOTIFY stateChanged)
    Q_PROPERTY(bool quickMenuOpen READ quickMenuOpen NOTIFY quickMenuChanged)
    Q_PROPERTY(bool gamescope READ gamescope CONSTANT)
    Q_PROPERTY(ControllerInput *controller READ controller CONSTANT)
    Q_PROPERTY(QString fontFamily READ fontFamily CONSTANT)
    Q_PROPERTY(int volume READ volume NOTIFY systemChanged)
    Q_PROPERTY(int brightness READ brightness NOTIFY systemChanged)
    Q_PROPERTY(bool hasBrightness READ hasBrightness NOTIFY systemChanged)
    Q_PROPERTY(QString powerProfile READ powerProfile NOTIFY systemChanged)
    Q_PROPERTY(QStringList powerProfiles READ powerProfiles NOTIFY systemChanged)
    Q_PROPERTY(QVariantList powerChoices READ powerChoices NOTIFY systemChanged)
public:
    // The launcher's own Gamescope app ID: outside Steam's range, the shortcuts' (high bit)
    // and game_library.py's stable IDs (0x40000000 and up).
    static constexpr uint32_t LauncherAppId = 0x3F000001;

    struct Options
    {
        QString profileDirectory, libraryScript, gameModeScript, start, controlSocket;
        QString python = QStringLiteral("python3");
        bool closeSteam = false;
    };
    explicit GameModeController(Options options, QObject *parent = nullptr);
    ~GameModeController() override;

    QVariantList games() const { return m_games; }
    bool loading() const { return m_scanner != nullptr; }
    QStringList problems() const { return m_problems; }
    QString state() const { return m_state; }
    QVariantMap current() const { return m_current; }
    QString message() const { return m_message; }
    bool quickMenuOpen() const { return m_quickMenuOpen; }
    bool gamescope() const { return m_gamescope.available(); }
    ControllerInput *controller() { return &m_input; }
    QString fontFamily() const { return classicInterfaceFontFamily(); }
    int volume() const { return m_volume; }
    int brightness() const { return m_brightness; }
    bool hasBrightness() const { return !m_backlight.isEmpty(); }
    QString powerProfile() const { return m_powerProfile; }
    QStringList powerProfiles() const { return m_powerProfiles; }
    QVariantList powerChoices() const;

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void play(const QString &id);
    Q_INVOKABLE void quitGame();
    Q_INVOKABLE void showSteam();
    Q_INVOKABLE void returnToDesktop();
    Q_INVOKABLE void setQuickMenuOpen(bool open);
    Q_INVOKABLE void registerWindows(QWindow *launcher, QWindow *quickMenu);
    // Per game: fps (0, 30, 40, 45, 60), upscaler (off, fsr, nis, linear, pixel), render ("" or WxH),
    // performance (bool). The quick menu's changes apply at once to the game that is playing.
    Q_INVOKABLE QVariantMap settings(const QString &id) const;
    Q_INVOKABLE void setSetting(const QString &id, const QString &key, const QVariant &value);
    Q_INVOKABLE void setVolume(int percent);
    Q_INVOKABLE void setBrightness(int percent);
    Q_INVOKABLE void setPowerProfile(const QString &profile);
    Q_INVOKABLE void sleep();

signals:
    void gamesChanged();
    void stateChanged();
    void quickMenuChanged();
    void systemChanged();
    void finished(int code);

private:
    QVariantMap entry(const QString &id) const;
    QVariantMap defaults(const QVariantMap &game) const;
    void applySettings(const QVariantMap &settings);
    void setState(const QString &state, const QString &message = {});
    void startSteamGame(const QString &gameId);
    bool startCommand(const QStringList &argv, const QVariantMap &environment);
    void poll();
    void endGame(const QString &message = {});
    void freeze(bool frozen);
    QList<int> steamGameProcesses() const;
    void stopSteam();
    void readSystem();
    void readCommand(const QString &line);
    static QString runText(const QString &program, const QStringList &arguments, int timeoutMs = 3000);

    Options m_options;
    GamescopeControl m_gamescope;
    ControllerInput m_input;
    QVariantList m_games;
    QStringList m_problems;
    QPointer<QProcess> m_scanner;
    QJsonObject m_saved;  // game-mode-settings.json
    QString m_state = QStringLiteral("library"), m_message;
    QVariantMap m_current, m_currentSettings;
    uint32_t m_appId = 0;
    QString m_steamGameId;  // a Steam (or Steam shortcut) game is playing
    QString m_unit;          // the scope holding a game Steam doesn't launch
    QString m_cgroup;
    QPointer<QProcess> m_process;
    bool m_seenWindow = false, m_steamStarted = false, m_frozen = false, m_quickMenuOpen = false;
    QElapsedTimer m_sinceStart, m_goneFor, m_sinceStop;
    QTimer m_poll;
    int m_counter = 0;
    QString m_powerBeforeGame;
    QPointer<QWindow> m_launcherWindow, m_quickMenuWindow;
    QLocalServer *m_server = nullptr;
    int m_volume = -1, m_brightness = -1;
    QString m_backlight, m_powerProfile;
    QStringList m_powerProfiles;
};
