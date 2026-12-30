// platinum-game-mode: Game Mode's launcher (docs/game-mode.md). The session supervisor runs it
// inside Gamescope (--steam) once the desktop has closed; when it exits, Gamescope ends and the
// supervisor starts a new desktop.
#include "controller_input.hpp"
#include "game_mode_controller.hpp"
#include <QCommandLineParser>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>

int main(int argc, char **argv)
{
    // Gamescope's controls are X11 properties on its Xwayland: the launcher is an X11 client.
    if (qEnvironmentVariableIsSet("DISPLAY") && !qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "xcb");
    qputenv("QT_FORCE_STDERR_LOGGING", "1");
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    QGuiApplication app(argc, argv);
    app.setApplicationName("platinum-game-mode");
    app.setApplicationDisplayName("Game Mode");

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption profile("profile", "The desktop profile (game profiles and settings).", "dir");
    const QCommandLineOption library("library", "game_library.py.", "file");
    const QCommandLineOption script("game-mode-script", "game_mode.py.", "file");
    const QCommandLineOption start("start", "A game to start at once (its library ID).", "id");
    const QCommandLineOption control("control-socket", "Where the supervisor's Command-Option-Escape arrives.", "path");
    const QCommandLineOption python("python", "The Python for the two scripts.", "program", "python3");
    const QCommandLineOption closeSteam("close-steam", "Close a Steam left running outside Game Mode.");
    parser.addOptions({profile, library, script, start, control, python, closeSteam});
    parser.process(app);
    if (!parser.isSet(profile) || !parser.isSet(library) || !parser.isSet(script))
    {
        qCritical("--profile, --library and --game-mode-script are needed");
        return 2;
    }

    GameModeController::Options options;
    options.profileDirectory = parser.value(profile);
    options.libraryScript = parser.value(library);
    options.gameModeScript = parser.value(script);
    options.start = parser.value(start);
    options.controlSocket = parser.value(control);
    options.python = parser.value(python);
    options.closeSteam = parser.isSet(closeSteam);
    GameModeController controller(options);
    QObject::connect(&controller, &GameModeController::finished, &app, &QCoreApplication::exit, Qt::QueuedConnection);

    qmlRegisterUncreatableType<ControllerInput>("PlatinumGameMode", 1, 0, "Controller", "the launcher's own");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("gameMode", &controller);
    engine.load(QUrl("qrc:/gamemode/GameMode.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    return app.exec();
}
