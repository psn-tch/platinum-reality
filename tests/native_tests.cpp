#include "applications/application_catalog.hpp"
#include "applications/application_appearance.hpp"
#include "applications/launch_environment.hpp"
#include "applications/emulator_launch.hpp"
#include "desktop/appearance_settings.hpp"
#include "desktop/desktop_items.hpp"
#include "desktop/manager.hpp"
#include "desktop/handheld.hpp"
#include "desktop/sticky_notes.hpp"
#include "desktop/input_settings.hpp"
#include "desktop/alert_sounds.hpp"
#include "desktop/attention.hpp"
#include "desktop/clipboard.hpp"
#include "desktop/menu_bridge.hpp"
#include "desktop/menu_broker.hpp"
#include "desktop/output_geometry.hpp"
#include "desktop/x11_bridge.hpp"
#include "desktop/surface_client.hpp"
#include "desktop/screenshot_service.hpp"
#include "desktop/system_controls.hpp"
#include "fake_bluez.hpp"
#include "fake_iwd.hpp"
#include "desktop/view_lifecycle.hpp"
#include "desktop/graphics_integration.hpp"
#include "desktop/host_pointer.hpp"
#ifdef PLATINUM_MULTI_DISPLAY_EXPERIMENT
#include "desktop/mirror_cursor.hpp"
#include "desktop/mirror_touch.hpp"
#include <QLineF>
#include <QtGui/private/qeventpoint_p.h>
#include <vector>
#endif
#include "native_keys.hpp"
#include <QBuffer>
#include <QClipboard>
#include <QMimeData>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDirIterator>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QQmlContext>
#include <QQmlComponent>
#include <QQuickItem>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QWaylandPointer>
#include <QWaylandClient>
#include <QWaylandQuickItem>
#include <QWaylandQuickShellSurfaceItem>
#include <QWaylandQuickOutput>
#include <QWaylandSeat>
#include <QWaylandSurfaceGrabber>
#include <QWaylandXdgDecorationManagerV1>
#include <QtTest>
#include <memory>
#include <atomic>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <wayland-server-core.h>

namespace
{
// Compositor focus is assigned before the external Qt client's queued window
// activation reaches its text widget. Like qWaitForWindowActive in same-process
// tests, use an explicit client acknowledgement before injecting ordinary text.
bool probeAcceptsTextInput(QDBusInterface &api)
{
    QDBusPendingReply<QString> reply = api.asyncCall("InputState");
    if (!QTest::qWaitFor([&] { return reply.isFinished(); }, 2000) || reply.isError())
        return false;
    const auto state = QJsonDocument::fromJson(reply.value().toUtf8()).object();
    return state.value("activeWindow").toBool() && state.value("textFocus").toBool();
}
#ifdef PLATINUM_MULTI_DISPLAY_EXPERIMENT
class ObservedHostPointer final : public QObject
{
  public:
    std::optional<QPointF> position;
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::MouseMove)
            position = static_cast<QMouseEvent *>(event)->position();
        return false;
    }
};
class ObservedMirrorTouch final : public QObject
{
  public:
    bool consume = false;
    std::vector<std::unique_ptr<QTouchEvent>> events;
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::TouchBegin || event->type() == QEvent::TouchUpdate ||
            event->type() == QEvent::TouchEnd || event->type() == QEvent::TouchCancel)
        {
            events.emplace_back(static_cast<QTouchEvent *>(event)->clone());
            if (consume) { event->accept(); return true; }
        }
        return false;
    }
};
// Experiment only: tests fit-to-screen rendering and absolute mouse routing.
// Wheel, drag-and-drop, relative capture and cursor mirroring are NOT supported
// by this proof and must be designed before exposing a production Mirror mode.
class ExperimentalMirrorInput final : public QObject
{
  public:
    QQuickView *view=nullptr;
    std::optional<DisplayLayout> layout;
    QRectF screen{1120,0,960,600};
    QRectF picture;
    bool forwarding=false;
    bool eventFilter(QObject *,QEvent *event) override
    {
        if(forwarding || (event->type()!=QEvent::MouseMove && event->type()!=QEvent::MouseButtonPress
                           && event->type()!=QEvent::MouseButtonRelease)) return false;
        auto *mouse=static_cast<QMouseEvent *>(event);
        if(!screen.contains(mouse->position())) return false;
        if(!picture.contains(mouse->position())) return true; // Letterboxing is not desktop content.
        const auto mapped=layout->hostToDesktop(mouse->position());
        if(!mapped) return true;
        QMouseEvent translated(mouse->type(),*mapped,*mapped,mouse->globalPosition(),mouse->button(),
                               mouse->buttons(),mouse->modifiers(),mouse->pointingDevice());
        translated.setTimestamp(mouse->timestamp());
        forwarding=true;
        QCoreApplication::sendEvent(view,&translated);
        forwarding=false;
        return true;
    }
};
#endif
class KeyCounter : public QObject
{
  public:
    int presses = 0;
    int mousePresses = 0, doubleClicks = 0;
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::KeyPress)
            ++presses;
        if (event->type() == QEvent::MouseButtonPress) ++mousePresses;
        if (event->type() == QEvent::MouseButtonDblClick) ++doubleClicks;
        return false;
    }
};
// Each scenario gets its own compositor, application profile and fixture files.
// The surrounding launcher supplies the private test-only bus and runtime.
class NativeScene
{
  public:
    QTemporaryDir files;
    PlatinumCompositor compositor; // As the desktop: it reports kept clipboards.
    QWaylandXdgShell shell{&compositor};
    QWaylandXdgDecorationManagerV1 decoration;
    std::unique_ptr<QWaylandQuickOutput> output;
    std::unique_ptr<DesktopOutputGeometry> outputGeometry;
    std::unique_ptr<NativeMenuBridge> bridge;
    X11Bridge x11;
    DesktopClientRetirement retireClients{&compositor};
    X11BridgeRetirement retireX11{&x11};
    QQuickView view;
    std::unique_ptr<NativeManager> manager;
    QTimer clientFlush;
    NativeScene()
    {
        view.resize(1120, 760);
        // Match the production view when the host compositor resizes this window.
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        // A failed third-party client must not reconnect to the next scenario.
        static uint nextSocket = 0;
        compositor.setSocketName("frankenstein-qualification-" + QByteArray::number(++nextSocket));
        decoration.setExtensionContainer(&compositor);
        decoration.setPreferredMode(QWaylandXdgToplevel::ServerSideDecoration);
        // Recorded fallback check only: a session without GPU client buffers.
        if (qEnvironmentVariable("FRANKENSTEIN_TEST_NO_GPU_BUFFERS") == "1")
            qputenv("QT_WAYLAND_HARDWARE_INTEGRATION", "wayland-egl");
        configureCompositorGraphics(); // Same startup selection as the desktop.
        compositor.create();
        shell.initialize();
        decoration.initialize();
        // Production output description. The baseline switch exists only for the
        // recorded before/after layout comparison; it is never a gate setting.
        if (qEnvironmentVariable("FRANKENSTEIN_OUTPUT_BASELINE") != "1")
            outputGeometry = std::make_unique<DesktopOutputGeometry>(&compositor, &view);
        else {
            output = std::make_unique<QWaylandQuickOutput>(&compositor, &view);
            output->setSizeFollowsWindow(true); // Recorded baseline only.
        }
        bridge = std::make_unique<NativeMenuBridge>(&compositor);
        manager = std::make_unique<NativeManager>(&compositor, &view, files.path(),
                                                  files.path() + "/profile", QString(),
                                                  QStringList{files.path() + "/applications"});
        QObject::connect(manager.get(), &NativeManager::errorOccurred, manager.get(),
                         [](const QString &message)
                         { qWarning().noquote() << "Shell:" << message; });
        manager->attachShell(&shell);
#ifdef PLATINUM_MULTI_DISPLAY_EXPERIMENT
        QObject::connect(manager.get(), &NativeManager::displayLayoutChanged, outputGeometry.get(), [this] {
            if(outputGeometry) outputGeometry->setDisplayLayout(manager->effectiveDisplayLayout());
        });
#endif
        manager->setX11Bridge(&x11);
        x11.start(compositor.socketName());
        QObject::connect(bridge.get(), &NativeMenuBridge::endpointChanged, manager.get(),
                         &NativeManager::setMenuEndpoint);
        view.rootContext()->setContextProperty("manager", manager.get());
        view.setSource(QUrl("qrc:/desktop/src/desktop/Desktop.qml"));
        // The production event loop flushes queued client events whenever it is
        // about to block. QTest::qWait and qWaitFor poll without blocking, so a
        // synthetic click could otherwise stay in the server buffer until the
        // client happened to send a request: the intermittent lost first click.
        clientFlush.setInterval(4);
        QObject::connect(&clientFlush, &QTimer::timeout, &clientFlush,
                         [this] { wl_display_flush_clients(compositor.display()); });
        clientFlush.start();
    }
    ~NativeScene()
    {
        releaseDesktopView(view);
    }
    bool show()
    {
        view.show();
        return view.status() != QQuickView::Error && QTest::qWaitForWindowExposed(&view);
    }
    QProcessEnvironment childEnvironment() const
    {
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("FRANKENSTEIN_ISOLATED", "1");
        env.insert("WAYLAND_DISPLAY", QString::fromUtf8(compositor.socketName()));
        env.insert("QT_QPA_PLATFORM", "wayland");
        env.insert("QT_QPA_PLATFORMTHEME", "kde");
        env.insert("QT_WAYLAND_DISABLE_WINDOWDECORATION", "1");
        env.insert("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION", "shm");
        env.insert("XDG_CONFIG_HOME", files.path() + "/config");
        env.insert("XDG_DATA_HOME", files.path() + "/data");
        env.insert("XDG_CACHE_HOME", files.path() + "/cache");
        env.remove("DISPLAY");
        env.remove("XAUTHORITY");
        env.remove("WAYLAND_SOCKET");
        x11.applyTo(env);
        return env;
    }
};
QByteArray bytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
QString externalApplicationPlugins()
{
    // An ordinary external browser cannot load an ASan-instrumented Qt plugin.
    // Instrumented gates explicitly supply the matching normal-build style;
    // the owned instrumented Qt probes retain their own instrumented plugin.
    return qEnvironmentVariable("FRANKENSTEIN_EXTERNAL_STYLE_DIRECTORY",
                                 QCoreApplication::applicationDirPath()+"/plugins");
}
// Fixture browsers stay silent: no user audio sockets, and libpulse keeps its
// runtime state in the disposable scene instead of the private XDG runtime.
void silenceFixtureAudio(QProcessEnvironment &env, const QString &root)
{
    env.insert("PIPEWIRE_RUNTIME_DIR", root + "/no-audio");
    env.insert("PULSE_SERVER", "unix:" + root + "/no-audio/native");
    env.insert("PULSE_RUNTIME_PATH", root + "/no-audio");
}
// Kernel wait channel of each thread in a hung fixture browser: names only.
void printThreadWaits(qint64 pid)
{
    const auto tasks = QDir(QString("/proc/%1/task").arg(pid)).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const auto &task : tasks.mid(0, 80))
    {
        const auto base = QString("/proc/%1/task/%2/").arg(pid).arg(task);
        const auto stat = bytes(base + "stat");
        const auto state = stat.mid(stat.lastIndexOf(')') + 2, 1);
        qInfo().noquote() << "Thread" << task << bytes(base + "comm").trimmed() << state
                          << bytes(base + "wchan");
    }
    // Only when a fixture opted in to a ptracer shim (diagnostics, never a gate).
    if (!qEnvironmentVariableIsSet("FRANKENSTEIN_FIXTURE_PTRACER"))
        return;
    QProcess gdb;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("DEBUGINFOD_URLS", "");
    gdb.setProcessEnvironment(env);
    gdb.setStandardOutputFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR") + "/hung-browser-stack.txt");
    gdb.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR") + "/hung-browser-gdb-stderr.txt");
    gdb.start("gdb", {"-p", QString::number(pid), "-batch", "-nx", "-ex", "set debuginfod enabled off",
                      "-ex", "thread apply 1 bt 60", "-ex", "thread apply all bt 12"});
    // Long enough for gdb to read Firefox's libraries without debuginfod; still well inside the
    // fixture watchdog. Opt-in diagnostics only.
    if (!gdb.waitForFinished(15000)) {
        gdb.kill();
        gdb.waitForFinished(1000);
        qInfo("Owned-browser stack capture reached its fifteen-second deadline");
    }
}
// Bounded input/activation protocol trace for one scene, printed only when a
// browser scenario fails. Interface/message names, object ids, coordinates and
// xdg states only: no key codes, text, titles or URLs.
class WireTrace
{
  public:
    explicit WireTrace(QWaylandCompositor &compositor)
    {
        m_clock.start();
        m_logger = wl_display_add_protocol_logger(compositor.display(), &WireTrace::record, this);
    }
    ~WireTrace()
    {
        wl_protocol_logger_destroy(m_logger);
    }
    void mark(const QString &note)
    {
        append(QStringLiteral("-- ") + note);
    }
    void print() const
    {
        // Marks plus the most recent traffic; startup commits are not useful.
        for (qsizetype i = 0; i < m_lines.size(); ++i)
            if (i >= m_lines.size() - 160 || m_lines.at(i).startsWith("-- ") ||
                m_lines.at(i).contains("xdg_toplevel") || m_lines.at(i).contains("wl_pointer") ||
                m_lines.at(i).contains("wl_keyboard") || m_lines.at(i).contains("wl_data_"))
                qInfo().noquote() << "Wire:" << m_lines.at(i);
    }

  private:
    static void record(void *data, wl_protocol_logger_type direction,
                       const wl_protocol_logger_message *m)
    {
        auto *self = static_cast<WireTrace *>(data);
        const QByteArray cls = wl_resource_get_class(m->resource), name = m->message->name;
        const bool event = direction == WL_PROTOCOL_LOGGER_EVENT;
        if (cls == "wl_pointer" && event && name == "frame")
            return;
        static const bool frames = qEnvironmentVariableIsSet("FRANKENSTEIN_WIRE_TRACE_FRAMES");
        if (!(cls == "wl_pointer" || (cls == "wl_keyboard" && name != "key" && name != "modifiers") ||
              cls.startsWith("wl_data_") ||
              cls == "xdg_toplevel" || cls == "xdg_popup" ||
              (cls == "zwp_linux_buffer_params_v1" && name == "create_immed") ||
              (cls == "xdg_surface" && name != "set_window_geometry") ||
              (frames && (cls == "wl_callback" || (cls == "wl_display" && name == "sync") ||
                          (cls == "wl_surface" && (name == "frame" || name == "commit"))))))
            return;
        QString line = QString::number(self->m_clock.elapsed()) + " " + (event ? "event " : "request ") +
                       QString::fromLatin1(cls + "." + name) + "#" +
                       QString::number(wl_resource_get_id(m->resource));
        if (cls == "zwp_linux_buffer_params_v1" && name == "create_immed")
            line += QString(" %1x%2 format=0x%3").arg(m->arguments[1].i).arg(m->arguments[2].i).arg(m->arguments[3].u,8,16,QChar('0'));
        if (cls == "wl_pointer" && event && (name == "enter" || name == "leave") && m->arguments[1].o)
            line += " surface#" + QString::number(wl_resource_get_id(
                                      reinterpret_cast<wl_resource *>(m->arguments[1].o)));
        if (cls == "wl_keyboard" && event && (name == "enter" || name == "leave") && m->arguments[1].o)
            line += " surface#" + QString::number(wl_resource_get_id(
                                      reinterpret_cast<wl_resource *>(m->arguments[1].o)));
        // Clipboard transfers: MIME type names only, never the transferred data.
        if ((cls == "wl_data_source" || cls == "wl_data_offer") &&
            (name == "offer" || name == "receive" || name == "send") && m->arguments[0].s)
        {
            // Standard type names only; owned drag types can carry tokens.
            const QByteArray mime(m->arguments[0].s);
            static const QRegularExpression safe(
                "^(text/[a-z0-9.+-]+(;charset=[a-z0-9-]+)?|image/[a-z0-9.+-]+|UTF8_STRING|STRING|TEXT|"
                "COMPOUND_TEXT|SAVE_TARGETS|chromium/x-[a-z-]+|application/x-moz-[a-z-]+)$");
            line += " " + (safe.match(QString::fromLatin1(mime)).hasMatch() ? QString::fromLatin1(mime)
                                                                             : QStringLiteral("other"));
        }
        if (cls == "wl_pointer" && event && name == "motion")
            line += QString(" %1,%2").arg(wl_fixed_to_double(m->arguments[1].f))
                        .arg(wl_fixed_to_double(m->arguments[2].f));
        if (cls == "wl_pointer" && event && name == "button")
            line += QString(" button=%1 state=%2").arg(m->arguments[2].u).arg(m->arguments[3].u);
        if (cls == "xdg_toplevel" && event && name == "configure")
        {
            line += QString(" %1x%2 states=").arg(m->arguments[0].i).arg(m->arguments[1].i);
            if (const auto *states = m->arguments[2].a)
                for (std::size_t i = 0; i < states->size / sizeof(uint32_t); ++i)
                    line += QString::number(static_cast<const uint32_t *>(states->data)[i]) + ",";
        }
        self->append(line);
    }
    void append(const QString &line)
    {
        if (m_lines.size() < 20000)
            m_lines.append(line);
    }
    wl_protocol_logger *m_logger = nullptr;
    QElapsedTimer m_clock;
    QStringList m_lines;
};
#ifdef PLATINUM_MULTI_DISPLAY_EXPERIMENT
// Actual wl_surface enter/leave events, paired with the client-side QScreen
// observations below. Track every surface separately to catch duplicate enters
// while a window's dominant output changes without leaving either monitor.
class OutputTrace
{
  public:
    explicit OutputTrace(QWaylandCompositor &compositor)
        : logger(wl_display_add_protocol_logger(compositor.display(), &OutputTrace::record, this)) {}
    ~OutputTrace() { wl_protocol_logger_destroy(logger); }
    QSet<QString> outputs(pid_t pid) const {
        QSet<QString> result;
        for(auto it=entered.cbegin();it!=entered.cend();++it)
            if(it.key().first==pid) result.unite(it.value());
        return result;
    }
    QString lastFullscreen;
    int unbalanced=0;
  private:
    static void record(void *data, wl_protocol_logger_type direction, const wl_protocol_logger_message *m) {
        auto *self=static_cast<OutputTrace *>(data);
        const QByteArray type=wl_resource_get_class(m->resource), name=m->message->name;
        if(type=="wl_surface" && name=="destroy" && direction==WL_PROTOCOL_LOGGER_REQUEST) {
            pid_t pid=0;
            wl_client_get_credentials(wl_resource_get_client(m->resource),&pid,nullptr,nullptr);
            self->entered.remove({pid,wl_resource_get_id(m->resource)});
        }
        if(type=="xdg_toplevel" && name=="set_fullscreen" && direction==WL_PROTOCOL_LOGGER_REQUEST) {
            auto *output=m->arguments[0].o ? QWaylandOutput::fromResource(
                reinterpret_cast<wl_resource *>(m->arguments[0].o)) : nullptr;
            self->lastFullscreen=output?output->property("platinumDisplayName").toString():QString();
        }
        if(type!="wl_surface" || direction!=WL_PROTOCOL_LOGGER_EVENT || (name!="enter" && name!="leave")) return;
        auto *output=QWaylandOutput::fromResource(reinterpret_cast<wl_resource *>(m->arguments[0].o));
        if(!output) return;
        const auto connector=output->property("platinumDisplayName").toString();
        pid_t pid=0;
        wl_client_get_credentials(wl_resource_get_client(m->resource),&pid,nullptr,nullptr);
        auto &active=self->entered[{pid,wl_resource_get_id(m->resource)}];
        if(name=="enter") {
            if(active.contains(connector)) ++self->unbalanced;
            active.insert(connector);
        } else {
            if(!active.remove(connector)) ++self->unbalanced;
        }
    }
    wl_protocol_logger *logger;
    QMap<QPair<pid_t,uint32_t>,QSet<QString>> entered;
};
#endif
// A line-oriented child process: the pointer probe and the host virtual-pointer driver.
class LineProcess
{
  public:
    QProcess process;
    QStringList lines;
    qsizetype read = 0;
    LineProcess()
    {
        process.setStandardErrorFile(QProcess::nullDevice());
        QObject::connect(&process, &QProcess::readyReadStandardOutput, &process, [this] {
            while (process.canReadLine())
                lines.append(QString::fromUtf8(process.readLine()).trimmed());
        });
    }
    ~LineProcess()
    {
        if (process.state() != QProcess::NotRunning)
        {
            process.kill();
            process.waitForFinished(3000);
        }
    }
    // The next unread line that starts with prefix; earlier unread lines are skipped.
    QString next(const QString &prefix, int timeout = 5000)
    {
        QString found;
        (void)QTest::qWaitFor([&] {
            while (read < lines.size())
                if (lines.at(read++).startsWith(prefix))
                {
                    found = lines.at(read - 1);
                    return true;
                }
            return false;
        }, timeout);
        return found;
    }
    // Unread lines starting with prefix, without consuming them.
    QStringList pending(const QString &prefix) const
    {
        QStringList result;
        for (qsizetype i = read; i < lines.size(); ++i)
            if (lines.at(i).startsWith(prefix))
                result.append(lines.at(i));
        return result;
    }
    void skip()
    {
        read = lines.size();
    }
    bool send(const QString &command, const QString &reply)
    {
        process.write(command.toUtf8() + "\n");
        return !next(reply).isEmpty();
    }
};
// A child that only this test spawns and reaps. Its pidfd names exactly that process, so a
// signal can never reach a reused PID. Its stdin and stdout are plain pipes, so another thread
// may send it a command while this one is blocked.
class OwnedProcess
{
  public:
    QStringList lines;
    ~OwnedProcess()
    {
        stop();
    }
    bool start(const QString &program, const QProcessEnvironment &environment)
    {
        int in[2], out[2];
        if (::pipe2(in, O_CLOEXEC) != 0)
            return false;
        if (::pipe2(out, O_CLOEXEC) != 0)
        {
            ::close(in[0]);
            ::close(in[1]);
            return false;
        }
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
        posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        const auto path = program.toLocal8Bit();
        QByteArrayList variables;
        for (const auto &variable : environment.toStringList())
            variables.push_back(variable.toLocal8Bit());
        std::vector<char *> envp;
        for (auto &variable : variables)
            envp.push_back(variable.data());
        envp.push_back(nullptr);
        char *argv[] = {const_cast<char *>(path.constData()), nullptr};
        const int spawned = posix_spawn(&m_pid, path.constData(), &actions, nullptr, argv, envp.data());
        posix_spawn_file_actions_destroy(&actions);
        ::close(in[0]);
        ::close(out[1]);
        m_in = in[1];
        m_out = out[0];
        ::fcntl(m_out, F_SETFL, O_NONBLOCK);
        if (spawned != 0)
            return false;
        // Nobody has reaped it yet, so the PID still names this child.
        m_pidfd = int(::syscall(SYS_pidfd_open, m_pid, 0));
        return m_pidfd >= 0;
    }
    int input() const
    {
        return m_in;
    }
    bool send(const QString &command)
    {
        const auto line = command.toUtf8() + '\n';
        return m_in >= 0 && ::write(m_in, line.constData(), size_t(line.size())) == line.size();
    }
    // The next unread line that starts with prefix; earlier unread lines are skipped.
    QString next(const QString &prefix, int timeout = 5000)
    {
        QString found;
        (void)QTest::qWaitFor([&] {
            pump();
            while (m_read < lines.size())
                if (lines.at(m_read++).startsWith(prefix))
                {
                    found = lines.at(m_read - 1);
                    return true;
                }
            return false;
        }, timeout);
        return found;
    }
    // The latest line, read or not, that starts with prefix, once there is one.
    QString latest(const QString &prefix, int timeout = 5000)
    {
        QString found;
        (void)QTest::qWaitFor([&] {
            pump();
            for (auto line = lines.crbegin(); line != lines.crend(); ++line)
                if (line->startsWith(prefix))
                {
                    found = *line;
                    return true;
                }
            return false;
        }, timeout);
        return found;
    }
    void stop()
    {
        if (m_pidfd >= 0)
        {
            ::syscall(SYS_pidfd_send_signal, m_pidfd, SIGKILL, nullptr, 0);
            siginfo_t info{};
            ::waitid(idtype_t(P_PIDFD), id_t(m_pidfd), &info, WEXITED);
            ::close(m_pidfd);
            m_pidfd = -1;
        }
        for (int *fd : {&m_in, &m_out})
            if (*fd >= 0)
            {
                ::close(*fd);
                *fd = -1;
            }
    }

  private:
    void pump()
    {
        char chunk[4096];
        ssize_t count;
        while (m_out >= 0 && (count = ::read(m_out, chunk, sizeof chunk)) > 0)
            m_buffer.append(chunk, count);
        for (qsizetype end; (end = m_buffer.indexOf('\n')) >= 0; m_buffer.remove(0, end + 1))
            lines.append(QString::fromUtf8(m_buffer.left(end)));
    }
    pid_t m_pid = -1;
    int m_pidfd = -1, m_in = -1, m_out = -1;
    qsizetype m_read = 0;
    QByteArray m_buffer;
};
// Watches this thread, which is the compositor's, from another. Whenever it has not run for 2 s,
// the watcher sends "release" to the paste probe itself, which then drains its stalled pipes. A
// compositor stuck writing into one therefore fails the test, rather than hanging it.
class Heartbeat
{
  public:
    explicit Heartbeat(int probeInput) : m_input(probeInput)
    {
        m_beat = now();
        QObject::connect(&m_timer, &QTimer::timeout, [this] { m_beat = now(); });
        m_timer.start(10);
        m_watcher = std::thread([this] {
            qint64 released = 0;
            while (!m_stop)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                const auto at = now(), gap = at - m_beat.load();
                m_worst = std::max(m_worst.load(), gap);
                if (gap > 2000 && at - released > 2000)
                {
                    released = at;
                    ++m_releases;
                    (void)!::write(m_input, "release\n", 8);
                }
            }
        });
    }
    ~Heartbeat()
    {
        m_stop = true;
        m_watcher.join();
    }
    // The longest the compositor's thread went without running, in milliseconds.
    qint64 worst() const
    {
        return m_worst;
    }
    int releases() const
    {
        return m_releases;
    }

  private:
    static qint64 now()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    int m_input;
    QTimer m_timer;
    std::atomic<qint64> m_beat{0}, m_worst{0};
    std::atomic<int> m_releases{0};
    std::atomic<bool> m_stop{false};
    std::thread m_watcher;
};
// Records org.freedesktop.Notifications signals as a client sees them on the session bus.
class NotificationSignals final : public QObject
{
    Q_OBJECT
  public:
    QList<QPair<uint, uint>> closed;
    QList<QPair<uint, QString>> actions;
  public slots:
    void notificationClosed(uint id, uint reason)
    {
        closed.append({id, reason});
    }
    void actionInvoked(uint id, const QString &key)
    {
        actions.append({id, key});
        order.append("action");
    }
    void activationToken(uint id, const QString &token)
    {
        tokens.append({id, token});
        order.append("token");
    }

  public:
    QList<QPair<uint, QString>> tokens;
    QStringList order;
};
} // namespace

class NativeTests : public QObject
{
    Q_OBJECT
    QVariantMap first(const NativeManager &manager, const QString &title)
    {
        for (const auto &value : manager.snapshot().value("windows").toList())
            if (value.toMap().value("title") == title)
                return value.toMap();
        return {};
    }
    // The compositor owns a 4 MiB clipboard of 'p': the application that copied it has quit.
    void retainLargeClipboard(NativeScene &scene)
    {
        auto &manager = *scene.manager;
        QProcess source;
        source.setProcessEnvironment(scene.childEnvironment());
        source.start(QCoreApplication::applicationDirPath() + "/native-probe", {"BigCopy"});
        const auto stop = qScopeGuard([&] {
            if (source.state() != QProcess::NotRunning)
            {
                source.kill();
                source.waitForFinished(3000);
            }
        });
        QTRY_VERIFY(!first(manager, "Native Probe BigCopy").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeBigCopy", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api), 3000);
        api.call("SetClipboard", QString(4 * 1024 * 1024, QChar('p')));
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard);
        QTRY_VERIFY_WITH_TIMEOUT(clipboard->kind() == "text" && clipboard->text().startsWith("pppp"), 10000);
        api.call("Finish");
        QTRY_COMPARE(source.state(), QProcess::NotRunning);
    }
    // Starts tests/paste_probe.c and waits until it has the keyboard.
    bool startPasteProbe(OwnedProcess &probe, NativeScene &scene)
    {
        return probe.start(QCoreApplication::applicationDirPath() + "/paste-probe", scene.childEnvironment()) &&
               !probe.latest("ready", 10000).isEmpty() && !probe.latest("focus", 5000).isEmpty();
    }
    // The number of the clipboard offer the probe was last given, once it is above after and no
    // newer one has followed for 300 ms (one shell copy can be offered more than once).
    int pasteOffer(OwnedProcess &probe, int after = -1)
    {
        const auto latest = [&] {
            bool ok = false;
            const int offer = probe.latest("selection ", 0).mid(10).toInt(&ok);
            return ok ? offer : -1;
        };
        if (!QTest::qWaitFor([&] { return latest() > after; }, 5000))
            return -1;
        for (int offer = latest();;)
        {
            QTest::qWait(300);
            if (latest() == offer)
                return offer;
            offer = latest();
        }
    }
    static int threadCount()
    {
        return int(QDir("/proc/self/task").entryList(QDir::Dirs | QDir::NoDotAndDotDot).size());
    }
    int command(const QVariantList &entries, const QString &label)
    {
        for (const auto &value : entries)
        {
            const auto item = value.toMap();
            if (item.value("label").toString() == label)
                return item.value("id").toInt();
            int child = command(item.value("children").toList(), label);
            if (child >= 0)
                return child;
        }
        return -1;
    }
    bool capture(QQuickView &view, const QString &name)
    {
        const auto evidence = qEnvironmentVariable(
            "FRANKENSTEIN_EVIDENCE_DIR", QCoreApplication::applicationDirPath() + "/artifacts");
        QDir().mkpath(evidence);
        return view.grabWindow().save(evidence + "/" + name);
    }
    QQuickItem *visualItem(QQuickItem *root, const QString &name)
    {
        if (root->objectName() == name)
            return root;
        for (auto *child : root->childItems())
            if (auto *found = visualItem(child, name))
                return found;
        return nullptr;
    }
    void surfaceGeometry(QQuickView &view, QQuickItem *root)
    {
        // Bounded numeric diagnostics only: no browser argv, URLs or titles.
        qInfo() << "Host logical size:" << view.size() << "DPR:" << view.devicePixelRatio()
                << "root size:" << (view.rootObject() ? view.rootObject()->size() : QSizeF());
        int remaining = 24;
        const auto visit = [&](auto &&self, QQuickItem *parent) -> void
        {
            if (!parent || remaining <= 0)
                return;
            if (auto *item = qobject_cast<QWaylandQuickItem *>(parent))
            {
                --remaining;
                qInfo() << "Surface local bounds:" << item->boundingRect()
                        << "scene bounds:" << item->mapRectToScene(item->boundingRect())
                        << "position:" << item->position() << "scale:" << item->scale()
                        << "visible:" << item->isVisible()
                        << "destination:" << (item->surface() ? item->surface()->destinationSize()
                                                             : QSize())
                        << "output scale:" << (item->output() ? item->output()->scaleFactor() : 0);
            }
            for (auto *child : parent->childItems())
                self(self, child);
        };
        visit(visit, root);
    }
    bool clickDesktopCommand(NativeScene &scene, const QString &action)
    {
        auto *bar = visualItem(scene.view.contentItem(), "bar-entry-1");
        if (!scene.manager->desktopActive() || !bar)
            return false;
        bar->parentItem()->ensurePolished();
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          bar->mapToScene(QPointF(bar->width() / 2, 13)).toPoint());
        auto *command = visualItem(scene.view.contentItem(), "desktop-command-" + action);
        if (!command || !command->isVisible() || !command->isEnabled())
            return false;
        command->parentItem()->ensurePolished(); // Layout before pointer hit-testing.
        if (command->width() <= 0 || command->height() <= 0)
            return false;
        QTest::mouseClick(
            &scene.view, Qt::LeftButton, {},
            command->mapToScene(QPointF(command->width() / 2, command->height() / 2)).toPoint());
        return true;
    }
    // ChatGPT-style saves: a fetched Blob through a temporary download link, a
    // server attachment and, in Chromium, the File System Access save picker.
    // Download handling stays at production defaults (no download preferences,
    // no user-dirs.dirs), so files land in $HOME/Downloads of a disposable home.
    void scriptGeneratedSaves(bool chromium)
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        const auto profile=scene.files.path()+"/profile";
        const auto home=scene.files.path()+"/home";
        const auto downloads=home+"/Downloads";
        QVERIFY(QDir().mkpath(downloads));
        if (!chromium) {
            QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
            QFile prefs(profile+"/browsers/firefox/prefs.js");
            QVERIFY(prefs.open(QIODevice::WriteOnly));
            prefs.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                        "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                        "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                        "user_pref(\"extensions.enabledScopes\",1);\n"
                        "user_pref(\"extensions.autoDisableScopes\",15);\n"
                        "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n");
            prefs.close();
        }
        QByteArray payload("Platinum Dreams script-generated save\n");
        for (int value=0; value<256; ++value) payload.append(char(value));
        const QByteArray report("name,value\nplatinum,9.2.2\n");
        const QByteArray page=
            "<!doctype html><title>Loading Script Fixture</title>"
            "<button id=go style='position:fixed;inset:0;font-size:32px'>Save fixture</button><script>"
            "let step=0;go.onclick=async()=>{try{step++;"
            "if(step==1){document.title='Blob fetch started';"
            "const url=URL.createObjectURL(await (await fetch('/payload.bin')).blob());"
            "document.title='Blob payload ready';"
            "const link=document.createElement('a');link.href=url;link.download='pdfixtureblob.bin';"
            "document.body.append(link);link.click();link.remove();"
            "setTimeout(()=>URL.revokeObjectURL(url),10000);document.title='Blob save clicked'}"
            "else if(step==2){const link=document.createElement('a');link.href='/attachment';"
            "document.body.append(link);link.click();link.remove();document.title='Attachment clicked'}"
            "else{const handle=await showSaveFilePicker({suggestedName:'pdfixturepicker.bin',startIn:'downloads'});"
            "const out=await handle.createWritable();await out.write(await (await fetch('/payload.bin')).blob());"
            "await out.close();document.title='Picker saved'}"
            "}catch(error){document.title='Fixture error '+error.name}};"
            "let loaded=false;const sized=()=>requestAnimationFrame(()=>{"
            "if(loaded)document.title='Script fixture ready '+innerWidth});"
            "addEventListener('load',()=>{loaded=true;sized()});addEventListener('resize',sized)"
            "</script>";
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (auto *socket=server.nextPendingConnection()) {
                connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
                connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                    auto request=socket->property("request").toByteArray()+socket->readAll();
                    socket->setProperty("request",request);
                    if (!request.contains("\r\n\r\n")) return;
                    QByteArray status="200 OK", type="text/html", extra, body=page;
                    if (request.startsWith("GET /payload.bin ")) {type="application/octet-stream";body=payload;}
                    else if (request.startsWith("GET /attachment ")) {
                        type="text/csv";body=report;
                        extra="Content-Disposition: attachment; filename=\"pdfixturereport.csv\"\r\n";
                    } else if (!request.startsWith("GET / ")) {status="404 Not Found";type="text/plain";body={};}
                    socket->write("HTTP/1.1 "+status+"\r\nContent-Type: "+type+"\r\n"+extra+"Content-Length: "+
                                  QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                    socket->disconnectFromHost();
                });
            }
        });
        frankenstein::applications::LaunchPlan plan;
        plan.program=chromium ? "/usr/bin/chromium" : "/usr/lib/firefox/firefox";
        const auto url=QString("http://127.0.0.1:%1/").arg(server.serverPort());
        // Chromium's flags only suppress first-run UI in the disposable profile.
        plan.arguments=chromium ? QStringList{"--no-first-run","--no-default-browser-check","--new-window",url}
                                : QStringList{"--new-window",url};
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QVERIFY2(prepareStyledApplication(plan,profile,error),qPrintable(error));
        auto env=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
                   QString::fromUtf8(scene.compositor.socketName()),profile,
                   externalApplicationPlugins());
        if (!X11Bridge::helperPath().isEmpty()) {
            QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
            scene.x11.applyTo(env); // Match production with both display protocols.
        }
        if (!chromium) env.insert("MOZ_GTK_TITLEBAR_DECORATION","client"); // Match the production launch path.
        if (qEnvironmentVariableIsSet("FRANKENSTEIN_FIXTURE_PTRACER")) {
            env.insert("LD_PRELOAD", qEnvironmentVariable("FRANKENSTEIN_FIXTURE_PTRACER"));
            env.insert("MOZ_CRASHREPORTER_DISABLE", "1");
        }
        env.insert("HOME",home);
        silenceFixtureAudio(env,scene.files.path());
        for (const auto &name : {"config","cache","data"}) QVERIFY(QDir().mkpath(profile+"/"+name));
        QProcess browser;
        browser.setProcessEnvironment(env);
        browser.setWorkingDirectory(home);
        browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+
                                     (chromium ? "/chromium-script-save-stderr.txt" : "/firefox-script-save-stderr.txt"));
        browser.setStandardOutputFile(QProcess::nullDevice());
        const auto closeBrowser=qScopeGuard([&] {
            if (browser.state()!=QProcess::NotRunning) {browser.kill();browser.waitForFinished(5000);}
        });
        WireTrace wire(scene.compositor);
        const auto failureCapture=qScopeGuard([&] {
            if(QTest::currentTestFailed()) {
                capture(scene.view,chromium ? "native-chromium-script-save-failure.png" : "native-firefox-script-save-failure.png");
                if (browser.state()==QProcess::Running) printThreadWaits(browser.processId());
                wire.print();
            }
        });
        browser.start(plan.program,plan.arguments);
        QVERIFY(browser.waitForStarted());
        qulonglong id=0;
        QVERIFY2(QTest::qWaitFor([&]{
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(value.toMap().value("title").toString().startsWith("Script fixture ready"))
                    {id=value.toMap().value("id").toULongLong();return true;}
            return false;
        },20000),"The browser did not load the script save fixture.");
        const auto title=[&] {
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(value.toMap().value("id").toULongLong()==id) return value.toMap().value("title").toString();
            return QString();
        };
        const auto reached=[&](const QString &state) {
            return QTest::qWaitFor([&]{return title().startsWith(state) || title().startsWith("Fixture error");},8000)
                   && title().startsWith(state);
        };
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        QVERIFY2(QFileInfo(QString("/proc/%1/exe").arg(liveSurfaceClientPid(client->surface()))).canonicalFilePath()
                     .endsWith(chromium ? "/chromium" : "/firefox"),
                 "The browser unexpectedly used the X11 bridge rather than native Wayland");
        manager.moveWindow(id,130,80);
        manager.resizeWindow(id,800,500);
        const auto sizeReady=[&] {
            for(const auto &entry:manager.snapshot().value("windows").toList())
                if(entry.toMap().value("id").toULongLong()==id)
                    return entry.toMap().value("width").toInt()==800 && entry.toMap().value("height").toInt()==500;
            return false;
        };
        QTRY_VERIFY(sizeReady());
        QVERIFY2(QTest::qWaitFor([&]{return title().startsWith("Script fixture ready 800");},5000),
                 qPrintable("The script fixture did not finish layout at the requested width: "+title()));
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        const auto click=[&] {
            wire.mark("click");
            const auto point=client->mapToScene(client->mapFromSurface(QPointF(200,300))).toPoint();
            QTest::mouseMove(&scene.view,point);
            QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
        };
        click();
        QVERIFY2(reached("Blob save clicked"),qPrintable("Unexpected page state: "+title()));
        QVERIFY2(QTest::qWaitFor([&]{return bytes(downloads+"/pdfixtureblob.bin")==payload;},8000),
                 "The browser did not save a script-generated Blob into its default download folder.");
        click();
        QVERIFY2(reached("Attachment clicked"),qPrintable("Unexpected page state: "+title()));
        QVERIFY2(QTest::qWaitFor([&]{return bytes(downloads+"/pdfixturereport.csv")==report;},8000),
                 "The browser did not save a server attachment into its default download folder.");
        if (chromium) {
            const auto chooser=[&] {
                for(const auto &value:manager.snapshot().value("windows").toList())
                    if(value.toMap().value("id").toULongLong()!=id) return value.toMap().value("id").toULongLong();
                return qulonglong(0);
            };
            click();
            QVERIFY2(QTest::qWaitFor([&]{return chooser()!=0;},8000),
                     qPrintable("showSaveFilePicker opened no chooser; page state: "+title()));
            // Chromium's GTK chooser arrives on its own Wayland connection without
            // an xdg-foreign parent. Wait for the compositor's keyboard focus.
            auto *dialog=qobject_cast<QWaylandQuickShellSurfaceItem *>(
                visualItem(scene.view.contentItem(),"client-"+QString::number(chooser())));
            QVERIFY2(dialog && QTest::qWaitFor([&]{return dialog->hasActiveFocus();},5000),
                     "The save chooser never received keyboard focus.");
            auto *dialogSurface=qobject_cast<QWaylandXdgSurface *>(dialog->shellSurface());
            QVERIFY(dialogSurface && dialogSurface->toplevel());
            // The oversized chooser is fitted to the desktop and must stay activated:
            // a fit sent before the client acknowledged activation used to drop it.
            QVERIFY2(QTest::qWaitFor([&]{
                         const auto size=dialogSurface->windowGeometry().size();
                         return size.width()<=scene.view.width()-12 && size.height()<=scene.view.height()-60
                                && dialogSurface->toplevel()->activated();},5000),
                     "The fitted save chooser was not left activated.");
            QVERIFY(capture(scene.view,"native-chromium-picker-dialog.png"));
            // Type over the selected base name; the saved file name proves the
            // keys reached Chromium's separate GTK connection.
            QVERIFY(typeAscii(&scene.view,"pdtyped"));
            // Then press Save as a person would: the header-bar button at the
            // top-right of the GTK chooser's window geometry.
            const auto geometry=dialogSurface->windowGeometry();
            const auto save=dialog->mapToScene(dialog->mapFromSurface(
                QPointF(geometry.right()-42,geometry.top()+22))).toPoint();
            // As a person clicks: the pointer arrives, then a press and a release apart. GTK 3's
            // chooser dropped a press that came in the same instant as the pointer (Chromium 159,
            // 2026-12-30: 4 runs in 5 failed); the compositor had delivered both.
            QTest::mouseMove(&scene.view,save);
            QTest::qWait(150);
            QTest::mousePress(&scene.view,Qt::LeftButton,{},save);
            QTest::qWait(80);
            QTest::mouseRelease(&scene.view,Qt::LeftButton,{},save);
            if(!reached("Picker saved")) {
                capture(scene.view,"native-chromium-picker-after-save.png");
                QFAIL(qPrintable("File System Access save failed: "+title()));
            }
            QTRY_COMPARE(chooser(),qulonglong(0));
            // The chooser's starting folder is Chromium's choice; accept either.
            QVERIFY2(bytes(home+"/pdtyped.bin")==payload || bytes(downloads+"/pdtyped.bin")==payload,
                     "The save picker did not write the typed file name.");
        }
        QVERIFY(capture(scene.view,chromium ? "native-chromium-script-saves.png" : "native-firefox-script-saves.png"));
        // Read-only guard: nothing may escape the disposable home.
        for (const auto *name : {"pdfixtureblob.bin","pdfixturereport.csv","pdfixturepicker.bin","pdtyped.bin"})
            for (const auto &folder : {QDir::homePath(),QDir::homePath()+"/Downloads"})
                QVERIFY2(!QFileInfo::exists(folder+"/"+name),"A fixture escaped the disposable home.");
        manager.closeWindow(id);
        QTRY_COMPARE_WITH_TIMEOUT(browser.state(),QProcess::NotRunning,10000);
    }
    // Xdg popups that Qt auto-created below a client item (menus, tooltips).
    QList<QWaylandQuickShellSurfaceItem *> popupItems(QQuickItem *client)
    {
        QList<QWaylandQuickShellSurfaceItem *> found;
        const auto visit=[&](auto &&self, QQuickItem *parent) -> void {
            for (auto *child : parent->childItems()) {
                if (auto *item=qobject_cast<QWaylandQuickShellSurfaceItem *>(child))
                    if (auto *xdg=qobject_cast<QWaylandXdgSurface *>(item->shellSurface()); xdg && xdg->popup())
                        found.append(item);
                self(self,child);
            }
        };
        visit(visit,client);
        return found;
    }
    // The reported daily-use path: right-click an image, choose Save Image As
    // from the browser's own xdg_popup menu with the pointer, accept a name.
    void contextMenuSaves(bool chromium)
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        const auto profile=scene.files.path()+"/profile";
        const auto home=scene.files.path()+"/home";
        const auto downloads=home+"/Downloads";
        QVERIFY(QDir().mkpath(downloads));
        if (!chromium) {
            QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
            QFile prefs(profile+"/browsers/firefox/prefs.js");
            QVERIFY(prefs.open(QIODevice::WriteOnly));
            prefs.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                        "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                        "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                        "user_pref(\"extensions.enabledScopes\",1);\n"
                        "user_pref(\"extensions.autoDisableScopes\",15);\n"
                        "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n");
            prefs.close();
        }
        QImage image(64,64,QImage::Format_RGB32);image.fill(QColor("#27a88a"));
        QByteArray picture;
        {
            QBuffer buffer(&picture);
            QVERIFY(buffer.open(QIODevice::WriteOnly) && image.save(&buffer,"PNG"));
        }
        const QByteArray page=
            "<!doctype html><title>Loading Menu Fixture</title>"
            "<img src='/photo.png' style='position:fixed;left:0;top:0;width:100%;height:100%'>"
            "<script>addEventListener('contextmenu',()=>{document.title='Context menu requested'});"
            "let loaded=false;const sized=()=>requestAnimationFrame(()=>{"
            "if(loaded)document.title='Menu fixture ready '+innerWidth});"
            "addEventListener('resize',sized);addEventListener('load',()=>{loaded=true;sized()})</script>";
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (auto *socket=server.nextPendingConnection()) {
                connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
                connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                    auto request=socket->property("request").toByteArray()+socket->readAll();
                    socket->setProperty("request",request);
                    if (!request.contains("\r\n\r\n")) return;
                    QByteArray status="200 OK", type="text/html", body=page;
                    if (request.startsWith("GET /photo.png ")) {type="image/png";body=picture;}
                    else if (!request.startsWith("GET / ")) {status="404 Not Found";type="text/plain";body={};}
                    socket->write("HTTP/1.1 "+status+"\r\nContent-Type: "+type+"\r\nContent-Length: "+
                                  QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                    socket->disconnectFromHost();
                });
            }
        });
        frankenstein::applications::LaunchPlan plan;
        plan.program=chromium ? "/usr/bin/chromium" : "/usr/lib/firefox/firefox";
        const auto url=QString("http://127.0.0.1:%1/").arg(server.serverPort());
        plan.arguments=chromium ? QStringList{"--no-first-run","--no-default-browser-check","--new-window",url}
                                : QStringList{"--new-window",url};
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QVERIFY2(prepareStyledApplication(plan,profile,error),qPrintable(error));
        auto env=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
                   QString::fromUtf8(scene.compositor.socketName()),profile,
                   externalApplicationPlugins());
        if (!X11Bridge::helperPath().isEmpty()) {
            QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
            scene.x11.applyTo(env);
        }
        if (!chromium) env.insert("MOZ_GTK_TITLEBAR_DECORATION","client"); // Match the production launch path.
        if (qEnvironmentVariableIsSet("FRANKENSTEIN_FIXTURE_PTRACER")) {
            env.insert("LD_PRELOAD", qEnvironmentVariable("FRANKENSTEIN_FIXTURE_PTRACER"));
            // Firefox otherwise names its crash helper as its only ptracer.
            env.insert("MOZ_CRASHREPORTER_DISABLE", "1");
        }
        if (!chromium && qEnvironmentVariableIsSet("FRANKENSTEIN_FIREFOX_WIDGET_LOG"))
            env.insert("MOZ_LOG","Widget:5,WidgetPopup:5,Focus:5"); // Disposable fixture diagnostics only.
        env.insert("HOME",home);
        silenceFixtureAudio(env,scene.files.path());
        for (const auto &name : {"config","cache","data"}) QVERIFY(QDir().mkpath(profile+"/"+name));
        QProcess browser;
        browser.setProcessEnvironment(env);
        browser.setWorkingDirectory(home);
        const auto prefix=QString(chromium ? "chromium" : "firefox");
        browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/"+prefix+"-context-save-stderr.txt");
        browser.setStandardOutputFile(QProcess::nullDevice());
        const auto closeBrowser=qScopeGuard([&] {
            if (browser.state()!=QProcess::NotRunning) {browser.kill();browser.waitForFinished(5000);}
        });
        WireTrace wire(scene.compositor);
        const auto failureCapture=qScopeGuard([&] {
            if(QTest::currentTestFailed()) {
                capture(scene.view,"native-"+prefix+"-context-save-failure.png");
                if (browser.state()==QProcess::Running) printThreadWaits(browser.processId());
            }
            if(QTest::currentTestFailed() || qEnvironmentVariableIsSet("FRANKENSTEIN_WIRE_TRACE"))
                wire.print();
        });
        QElapsedTimer clock;
        qulonglong id=0;
        QWaylandQuickShellSurfaceItem *client=nullptr;
        const auto title=[&] {
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(value.toMap().value("id").toULongLong()==id) return value.toMap().value("title").toString();
            return QString();
        };
        // Firefox 158 hangs while creating the FIRST context-menu popup of a process, about 2.5% of
        // launches, also under plain Sway without this compositor (HANDOFF, 2026-10-20). Rocky's
        // warm-up menu takes that first popup; the 200-run measurement (2026-11-02) failed only
        // there (5/200), never on the asserted menus after it. A hung Firefox never recovers, so a
        // hung warm-up gets one fresh Firefox, said in the log. Every menu after it stays asserted.
        for (int launch=0; ; ++launch) {
            clock.start();
            browser.start(plan.program,plan.arguments);
            QVERIFY(browser.waitForStarted());
            id=0;
            QVERIFY2(QTest::qWaitFor([&]{
                for(const auto &value:manager.snapshot().value("windows").toList())
                    if(value.toMap().value("title").toString().startsWith("Menu fixture ready"))
                        {id=value.toMap().value("id").toULongLong();return true;}
                return false;
            },20000),"The browser did not load the context-menu fixture.");
            client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            QVERIFY(client);
            QVERIFY2(QFileInfo(QString("/proc/%1/exe").arg(liveSurfaceClientPid(client->surface()))).canonicalFilePath()
                         .endsWith(chromium ? "/chromium" : "/firefox"),
                     "The context-menu browser unexpectedly used the X11 bridge rather than native Wayland");
            if (chromium)
                break;
            manager.activate(id);
            QTRY_VERIFY(client->hasActiveFocus());
            const auto point=client->mapToScene(client->mapFromSurface(QPointF(240,260))).toPoint();
            QTest::mouseMove(&scene.view,point);
            QTest::qWait(50);
            QTest::mouseClick(&scene.view,Qt::RightButton,{},point);
            const bool mapped=QTest::qWaitFor([&]{return title().startsWith("Context menu requested") &&
                popupItems(client).size()==1 && popupItems(client).first()->boundingRect().height()>100;},5000);
            if (!mapped && launch==0) {
                qInfo("Firefox's first context-menu popup hung (the known Firefox bug); starting a fresh Firefox once.");
                capture(scene.view,"native-firefox-context-warmup-hung.png");
                if (browser.state()==QProcess::Running) printThreadWaits(browser.processId());
                browser.kill();
                QVERIFY(browser.waitForFinished(5000));
                const auto gone=id;
                QTRY_VERIFY_WITH_TIMEOUT(!visualItem(scene.view.contentItem(),"client-"+QString::number(gone)),5000);
                continue;
            }
            QVERIFY2(mapped,"Firefox's warm-up context menu did not map in a fresh Firefox either.");
            QVERIFY(capture(scene.view,"native-firefox-context-warmup.png"));
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Escape,{},1);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Escape,{},1);
            QTRY_VERIFY(popupItems(client).isEmpty());
            QTRY_VERIFY(client->hasActiveFocus());
            break;
        }
        manager.moveWindow(id,130,80);
        manager.resizeWindow(id,800,500);
        const auto sizeReady=[&] {
            for(const auto &entry:manager.snapshot().value("windows").toList())
                if(entry.toMap().value("id").toULongLong()==id)
                    return entry.toMap().value("width").toInt()==800 && entry.toMap().value("height").toInt()==500;
            return false;
        };
        QTRY_VERIFY(sizeReady());
        if (chromium) {
            // Chromium draws its own frame inside a shadow. Dragged to the top, its visible edge
            // (not the shadow) meets the menu bar.
            manager.moveWindow(id,130,0);
            auto *frameItem=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            auto *frameXdg=frameItem?qobject_cast<QWaylandXdgSurface *>(frameItem->shellSurface()):nullptr;
            QVERIFY(frameXdg && !frameXdg->windowGeometry().topLeft().isNull());
            QTRY_COMPARE(frameItem->mapToScene(frameItem->mapFromSurface(QPointF(frameXdg->windowGeometry().topLeft()))),
                         QPointF(130,20));
            manager.moveWindow(id,130,80);
        }
        // The content process has laid out and painted at the new size.
        QVERIFY2(QTest::qWaitFor([&]{return title().startsWith("Menu fixture ready 800");},5000),
                 qPrintable("The page never settled after the resize; state: "+title()));
        wire.mark("activate");
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        // Diagnostics only (never set by a gate): pause between the resize and the right-click,
        // to tell Firefox's own popup-creation hang (a timing race?) from a compositor cause.
        if (const auto settle = qEnvironmentVariableIntValue("FRANKENSTEIN_CONTEXT_MENU_SETTLE_MS"); settle > 0)
            QTest::qWait(qMin(settle, 5000));
        // Twice: the second Save Image As froze Firefox with its chooser behind (Lily Hewitt, 2026-10-22).
        for (int round = 0; round < 2; ++round) {
        const QString saveName = round == 0 ? "pdmenusaved" : "pdmenusecond";
        if (round > 0) { manager.activate(id); QTRY_VERIFY(client->hasActiveFocus()); QTest::qWait(300); }
            const auto point=client->mapToScene(client->mapFromSurface(QPointF(240,260))).toPoint();
            wire.mark("right-click");
            QTest::mouseMove(&scene.view,point);
            QTest::qWait(50);
            QTest::mousePress(&scene.view,Qt::RightButton,{},point);
            QTest::qWait(80);
            QTest::mouseRelease(&scene.view,Qt::RightButton,{},point);
            // Diagnostics for a failure: did the client's input region accept that point?
            // (A stalled Firefox may have left its region excluding it; see HANDOFF 2026-10-21.)
            const bool regionContains=client->inputRegionContains(client->mapFromScene(QPointF(point)));
            QVERIFY2(QTest::qWaitFor([&]{return title().startsWith("Context menu requested");},5000),
                     qPrintable("The page did not receive the right-click; state: "+title()+
                                "; input region contained the point: "+(regionContains?"yes":"no")));
            QVERIFY2(QTest::qWaitFor([&]{return popupItems(client).size()==1 &&
                                                popupItems(client).first()->boundingRect().height()>100;},5000),
                     "The browser's context menu popup never appeared.");
            QTest::qWait(300); // Menus ignore activation for a moment after opening.
            auto *menu=popupItems(client).first();
            const auto bounds=menu->mapRectToScene(menu->boundingRect());
            qInfo()<<"Context popup scene bounds:"<<bounds<<"at"<<clock.elapsed()<<"ms";
            QVERIFY(capture(scene.view,"native-"+prefix+"-context-menu.png"));
            // Both browsers list Open Image in New Tab, then Save Image As. Row
            // metrics (shadow inset plus padding, row height) are each browser's own;
            // inspect the menu capture first if a browser update reorders the menu.
            const auto row=chromium ? QPointF(90,23.6+29.4*1.5) : QPointF(60,8.7+23*1.5);
            const auto item=(bounds.topLeft()+row).toPoint();
            QTest::mouseMove(&scene.view,item-QPoint(0,6));
            QTest::qWait(60);
            QTest::mouseMove(&scene.view,item);
            QTest::qWait(120);
            QVERIFY(capture(scene.view,"native-"+prefix+"-context-menu-hover.png"));
            QTest::mousePress(&scene.view,Qt::LeftButton,{},item);
            // Clicking a popup must not move keyboard focus off the window: Qt then
            // deactivates the toplevel and both browsers dismiss the open menu.
            QCOMPARE(scene.compositor.defaultSeat()->keyboardFocus(),client->surface());
            QTest::qWait(60);
            QTest::mouseRelease(&scene.view,Qt::LeftButton,{},item);
            qInfo()<<"Menu item released at"<<clock.elapsed()<<"ms";
            const auto chooser=[&] {
                for(const auto &value:manager.snapshot().value("windows").toList())
                    if(value.toMap().value("id").toULongLong()!=id) return value.toMap().value("id").toULongLong();
                return qulonglong(0);
            };
            QVERIFY2(QTest::qWaitFor([&]{return chooser()!=0;},8000),
                     qPrintable("Save Image As opened no chooser; popups left: "+
                                QString::number(popupItems(client).size())+"; page state: "+title()));
            QVERIFY2(popupItems(client).isEmpty(),"The context menu stayed open over the chooser.");
            auto *dialog=qobject_cast<QWaylandQuickShellSurfaceItem *>(
                visualItem(scene.view.contentItem(),"client-"+QString::number(chooser())));
            QVERIFY2(dialog && QTest::qWaitFor([&]{return dialog->hasActiveFocus();},5000),
                     "The save chooser never received keyboard focus.");
            auto *dialogSurface=qobject_cast<QWaylandXdgSurface *>(dialog->shellSurface());
            QVERIFY(dialogSurface && dialogSurface->toplevel());
            QVERIFY2(QTest::qWaitFor([&]{
                         const auto size=dialogSurface->windowGeometry().size();
                         return size.width()<=scene.view.width()-12 && size.height()<=scene.view.height()-60
                                && dialogSurface->toplevel()->activated();},5000),
                     "The save chooser was not fitted to the desktop and activated.");
            QTest::qWait(250); // GTK selects the suggested base name after mapping.
            qInfo()<<"Chooser focused at"<<clock.elapsed()<<"ms";
            QVERIFY(capture(scene.view,"native-"+prefix+"-context-chooser.png"));
            QVERIFY(typeAscii(&scene.view,saveName.toLatin1()));
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Return,{},28);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Return,{},28);
            const auto saved=[&] {
                for (const auto &folder : {home,downloads})
                    for (const auto &name : {saveName+".png",saveName})
                        if (bytes(folder+"/"+name)==picture) return true;
                return false;
            };
            if (chromium && !QTest::qWaitFor(saved,2500)) {
                // Record whether Return reached Chromium's GTK chooser, then press its
                // Save button as the existing picker workflow does.
                qInfo()<<"Chromium chooser did not save on Return";
                QVERIFY(capture(scene.view,"native-chromium-context-return.png"));
                const auto geometry=dialogSurface->windowGeometry();
                const auto save=dialog->mapToScene(dialog->mapFromSurface(
                    QPointF(geometry.right()-42,geometry.top()+22))).toPoint();
                QTest::mouseMove(&scene.view,save);
                QTest::mouseClick(&scene.view,Qt::LeftButton,{},save);
            }
            QVERIFY2(QTest::qWaitFor(saved,8000),"Save Image As did not write the image under the typed name.");
            qInfo()<<"Image saved at"<<clock.elapsed()<<"ms";
            QTRY_COMPARE(chooser(),qulonglong(0));
            qInfo()<<"Chooser closed at"<<clock.elapsed()<<"ms";
            QTRY_VERIFY(client->hasActiveFocus());
            qInfo()<<"Browser refocused at"<<clock.elapsed()<<"ms";
        }
        for (const auto *name : {"pdmenusaved.png","pdmenusaved","pdmenusecond.png","pdmenusecond"})
            for (const auto &folder : {QDir::homePath(),QDir::homePath()+"/Downloads"})
                QVERIFY2(!QFileInfo::exists(folder+"/"+name),"A fixture escaped the disposable home.");
        QTest::qWait(300);
        qInfo()<<"Popups open before close:"<<popupItems(client).size();
        QVERIFY(capture(scene.view,"native-"+prefix+"-context-saved.png"));
        manager.closeWindow(id);
        const bool closed=QTest::qWaitFor([&]{return browser.state()==QProcess::NotRunning;},6000);
        if (!closed) {
            qInfo()<<"Browser still open 6 s after close; popups:"<<popupItems(client).size()
                   <<"windows:"<<manager.rowCount();
            QVERIFY(capture(scene.view,"native-"+prefix+"-context-close-ignored.png"));
        }
        QVERIFY2(closed,"The browser ignored the window close request after saving.");
    }
  private slots:
    void destroyedCommittedBufferCanRepaintButNullAttachmentUnmaps()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        LineProcess probe;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath()+"/pointer-probe",{});
        QVERIFY(probe.process.waitForStarted());
        QVERIFY(!probe.next("ready").isEmpty());
        QTRY_VERIFY(!first(*scene.manager,"Pointer Probe").isEmpty());
        const auto id=first(*scene.manager,"Pointer Probe").value("id").toULongLong();
        QVERIFY(probe.send("replace-buffer","buffer-recovered"));
        QTRY_COMPARE(first(*scene.manager,"Pointer Probe").value("width").toInt(),320);
        QTRY_COMPARE(first(*scene.manager,"Pointer Probe").value("height").toInt(),240);
        QCOMPARE(first(*scene.manager,"Pointer Probe").value("id").toULongLong(),id);
        QVERIFY(capture(scene.view,"recovered-committed-buffer.png"));
        QVERIFY(probe.send("unmap","unmapped"));
        QTRY_VERIFY(first(*scene.manager,"Pointer Probe").isEmpty());
        probe.process.write("quit\n");
        QTRY_COMPARE(probe.process.state(),QProcess::NotRunning);
        QCOMPARE(probe.process.exitCode(),0);
    }
#ifdef PLATINUM_MULTI_DISPLAY_EXPERIMENT
    void monitorBarsKeepIndependentSelectionAndSwitchOnlyLocalWindows()
    {
        const auto ipc = qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."), "Requires owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s", ipc, QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(), 0);
        QTRY_COMPARE(scene.view.size(), QSize(2080, 760));
        const QString left = "HEADLESS-1", right = "HEADLESS-2";
        const auto layout = DisplayLayout::create({{left, {0, 0, 1120, 760}, 1.5, "normal"},
                                                   {right, {1120, 0, 960, 600}, 2, "90"}},
                                                  left, DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        auto &manager = *scene.manager;
        manager.setDisplayLayout(*layout);
        QProcess shared, terminal;
        for (auto *process : {&shared, &terminal})
            process->setProcessEnvironment(scene.childEnvironment());
        const auto cleanup = qScopeGuard([&] {
            for (auto *process : {&shared, &terminal})
                if (process->state() != QProcess::NotRunning) { process->kill(); process->waitForFinished(3000); }
        });
        const auto program = QCoreApplication::applicationDirPath() + "/native-probe";
        shared.start(program, {"Grouped", "--two-windows"});
        terminal.start(program, {"Terminal"});
        QVERIFY(shared.waitForStarted() && terminal.waitForStarted());
        const auto window = [&](const QString &title) { return first(manager, title).value("id").toULongLong(); };
        QTRY_VERIFY(window("Native Probe Grouped") && window("Native Probe Grouped second") &&
                    window("Native Probe Terminal"));
        const auto firstWindow = window("Native Probe Grouped");
        const auto secondWindow = window("Native Probe Grouped second");
        const auto terminalWindow = window("Native Probe Terminal");
        QVERIFY(firstWindow != secondWindow);
        manager.moveWindow(firstWindow, 180, 180);
        manager.moveWindow(secondWindow, 1280, 180);
        manager.moveWindow(terminalWindow, 1420, 200);
        const auto local = [&](const QString &output) { return manager.monitorContext(output).value("applications").toList(); };
        const auto selection = [&](const QString &output) { return manager.monitorContext(output).value("window").toULongLong(); };
        QTRY_COMPARE(local(left).size(), 1);
        QTRY_COMPARE(local(right).size(), 2);
        const auto grouped = local(left).first().toMap().value("id").toULongLong();
        QVERIFY(grouped);
        manager.activate(terminalWindow);
        manager.activateMonitorApplication(left, grouped);
        QCOMPARE(manager.activeWindowId(), firstWindow);
        QCOMPARE(selection(right), terminalWindow);

        // The inactive monitor still has Terminal's exported menu. Its File command
        // must reach that provider even while the Browser is focused on the left.
        auto *rightBar = visualItem(scene.view.contentItem(), "desktop-menu-bar-HEADLESS-2");
        QVERIFY(rightBar);
        auto *rightBroker = manager.monitorContext(right).value("broker").value<QObject *>();
        QVERIFY(rightBroker);
        QTRY_VERIFY(!rightBroker->property("menus").toList().isEmpty());
        auto *fileTitle = visualItem(rightBar, "bar-entry-1");
        QVERIFY(fileTitle);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          fileTitle->mapToScene(fileTitle->boundingRect().center()).toPoint());
        QTRY_COMPARE(manager.activeWindowId(), terminalWindow);
        const auto opened = [&] {
            const auto *popup = scene.view.rootObject()->property("exportPopup").value<QObject *>();
            return popup && popup->property("opened").toBool() && !rightBroker->property("busy").toBool();
        };
        QTRY_VERIFY2(opened(), "The right monitor's exported File menu did not finish preparing");
        const auto file = rightBroker->property("menus").toList().first().toMap();
        const auto action = file.value("children").toList().first().toMap().value("id").toInt();
        QPointer<QQuickItem> increment;
        QTRY_VERIFY((increment = visualItem(scene.view.contentItem(), "menu-command-" + QString::number(action))) &&
                    increment->isVisible() && increment->isEnabled() && increment->width() > 0);
        QVERIFY(increment->property("text").toString().contains("Increment Probe"));
        increment->parentItem()->ensurePolished();
        const auto point = increment->mapToScene(increment->boundingRect().center()).toPoint();
        QVERIFY2(rightBar->x() <= point.x() && point.x() < rightBar->x() + rightBar->width(),
                 "The exported menu item is outside the right monitor");
        QSignalSpy triggered(increment, SIGNAL(triggered()));
        QVERIFY(triggered.isValid());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          point);
        QTRY_COMPARE_WITH_TIMEOUT(triggered.size(), 1, 3000);
        QDBusInterface terminalProbe("org.frankenstein.NativeProbeTerminal", "/Probe", "org.frankenstein.NativeProbe");
        QDBusInterface browserProbe("org.frankenstein.NativeProbeGrouped", "/Probe", "org.frankenstein.NativeProbe");
        QVERIFY(terminalProbe.isValid() && browserProbe.isValid());
        QTRY_COMPARE(QDBusReply<int>(terminalProbe.call("Counter")).value(), 1);
        QCOMPARE(QDBusReply<int>(browserProbe.call("Counter")).value(), 0);
        QTRY_VERIFY(!manager.menuOpen());

        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(850, 420));
        QTRY_COMPARE(selection(left), qulonglong(0));
        QCOMPARE(selection(right), terminalWindow);
        manager.activateMonitorApplication(left, grouped);
        manager.activateMonitorApplication(right, grouped);
        QCOMPARE(manager.activeWindowId(), secondWindow);
        QCOMPARE(selection(left), firstWindow);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(1900, 430));
        QTRY_COMPARE(selection(right), qulonglong(0));
        QCOMPARE(selection(left), firstWindow);
        manager.activateMonitorApplication(right, grouped);
        QCOMPARE(manager.activeWindowId(), secondWindow);
        manager.moveWindow(firstWindow, 1330, 300);
        QTRY_VERIFY(local(left).isEmpty());
        QCOMPARE(local(right).size(), 2); // Same application still appears once.
        manager.activateMonitorApplication(left, grouped);
        QCOMPARE(manager.activeWindowId(), secondWindow);
        manager.activateMonitorApplication(right, grouped);
        QCOMPARE(manager.activeWindowId(), secondWindow); // The most recent local window.

        // Fullscreen covers just the window's monitor, including when focus moves
        // to Finder on the other monitor. Leaving fullscreen restores that bar.
        auto *leftBar = visualItem(scene.view.contentItem(), "desktop-menu-bar");
        QVERIFY(leftBar);
        manager.activate(terminalWindow);
        const QDBusReply<bool> fullscreen = terminalProbe.call("FullScreenOn", right);
        QVERIFY(fullscreen.isValid() && fullscreen.value());
        QTRY_VERIFY(first(manager, "Native Probe Terminal").value("fullScreen").toBool());
        QTRY_VERIFY(!rightBar->isVisible());
        QVERIFY(leftBar->isVisible());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(850, 420));
        QTRY_COMPARE(selection(left), qulonglong(0));
        QCOMPARE(selection(right), terminalWindow);
        QVERIFY(!rightBar->isVisible());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(20, 8));
        QTRY_VERIFY(manager.menuOpen());
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_VERIFY(!manager.menuOpen());
        QVERIFY(terminalProbe.call("SetFullScreen", false).type() == QDBusMessage::ReplyMessage);
        QTRY_VERIFY(!first(manager, "Native Probe Terminal").value("fullScreen").toBool());
        QTRY_VERIFY(rightBar->isVisible());

        // Withdraw a logical output while its menu is open, as the supervisor
        // would report after an unplug. The actual displays remain untouched.
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(1140, 8));
        QTRY_VERIFY(manager.menuOpen());
        const auto remaining = DisplayLayout::create({{left, {0, 0, 1120, 760}, 1.5, "normal"}},
                                                    left, DisplayLayout::Mode::Extend);
        QVERIFY(remaining);
        const auto position = [&](const QString &title) {
            const auto record = first(manager, title);
            return QPoint(record.value("x").toInt(), record.value("y").toInt());
        };
        const auto browserHome = position("Native Probe Grouped second");
        manager.setDisplayLayout(*remaining);
        QTRY_VERIFY(!manager.menuOpen());
        QTRY_VERIFY(!visualItem(scene.view.contentItem(), "desktop-menu-bar-HEADLESS-2"));
        for (const auto &title : {"Native Probe Grouped", "Native Probe Grouped second", "Native Probe Terminal"})
            QTRY_VERIFY(first(manager, title).value("x").toInt() < 1120 && window(title));
        QCOMPARE(window("Native Probe Terminal"), terminalWindow);
        manager.moveWindow(terminalWindow, 300, 310);

        manager.setDisplayLayout(*layout);
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "desktop-menu-bar-HEADLESS-2"));
        QTRY_COMPARE(position("Native Probe Grouped second"), browserHome);
        QCOMPARE(position("Native Probe Terminal"), QPoint(300, 310));
        QCOMPARE(local(right).size(), 1); // Both browser windows are back.
        manager.moveWindow(terminalWindow, 1420, 200);
        QTRY_COMPARE(local(right).size(), 2);
        qulonglong terminalId = 0;
        for (const auto &app : local(right))
            if (app.toMap().value("id").toULongLong() != grouped)
                terminalId = app.toMap().value("id").toULongLong();
        QVERIFY(terminalId);
        manager.activateMonitorApplication(right, terminalId);
        QCOMPARE(manager.activeWindowId(), terminalWindow);
    }
    void nativeClientsSeeMonitorsAndKeepOutputMembership()
    {
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires owned two-output venue");
        NativeScene scene;
        OutputTrace wire(scene.compositor);
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const QVector<DisplayOutput> outputs{{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                             {"HEADLESS-2",{1120,0,960,600},2,"90"}};
        const auto layout=DisplayLayout::create(outputs,"HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        QTRY_COMPARE(([&]{const auto values=scene.compositor.outputs();return std::count_if(values.cbegin(),values.cend(),[](auto *output){return !output->property("platinumRetired").toBool();});})(),2);
        QProcess probe;
        auto probeEnvironment=scene.childEnvironment();
        if(qEnvironmentVariableIsSet("FRANKENSTEIN_OUTPUT_TRACE")) {
            probeEnvironment.insert("WAYLAND_DEBUG","client");
            probe.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/owned-output-client-trace.txt");
        }
        probe.setProcessEnvironment(probeEnvironment);
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Outputs"});
        QVERIFY(probe.waitForStarted());
        auto &manager=*scene.manager;
        const auto diagnose=qScopeGuard([&]{if(QTest::currentTestFailed()) {
            qWarning()<<"Output probe process"<<probe.state()<<probe.exitCode()<<probe.readAllStandardError().right(18000);
            qWarning()<<"Output failure state"<<QJsonDocument::fromVariant(manager.snapshot()).toJson(QJsonDocument::Compact);
            for(auto *surface:scene.compositor.surfaces()) for(auto *view:surface->views()) {
                auto *item=qobject_cast<QWaylandQuickItem *>(view->renderObject());
                if(item) qWarning()<<"Output surface"<<liveSurfaceClientPid(surface)<<surface->hasContent()
                    <<item->isVisible()<<item->mapRectToScene(item->boundingRect())
                    <<(view->output()?view->output()->property("platinumDisplayName"):QVariant())
                    <<(view->output()?bool(view->output()->resourceForClient(surface->client())):false);
            }
            capture(scene.view,"output-membership-failure.png");
        }});
        QTRY_VERIFY(!first(manager,"Native Probe Outputs").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeOutputs","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        const auto screens=[&]{return QJsonDocument::fromJson(QDBusReply<QString>(api.call("Screens")).value().toUtf8()).array();};
        const auto screen=[&](QString name) {
            for(const auto &value:screens()) if(value.toObject().value("name").toString()==name) return value.toObject();
            return QJsonObject();
        };
        QTRY_COMPARE(screens().size(),2);
        QTRY_COMPARE(screen("HEADLESS-1").value("width").toInt(),1120);
        QCOMPARE(screen("HEADLESS-1").value("height").toInt(),760);
        QCOMPARE(screen("HEADLESS-1").value("x").toInt(),0);
        QCOMPARE(screen("HEADLESS-1").value("dpr").toDouble(),1.0);
        QCOMPARE(screen("HEADLESS-2").value("width").toInt(),960);
        QCOMPARE(screen("HEADLESS-2").value("height").toInt(),600);
        QCOMPARE(screen("HEADLESS-2").value("x").toInt(),1120);
        QCOMPARE(screen("HEADLESS-2").value("dpr").toDouble(),1.0);
        const auto currentId=[&]{return first(manager,"Native Probe Outputs").value("id").toULongLong();};
        const auto pid=pid_t(probe.processId());
        manager.moveWindow(currentId(),100,80);
        QTRY_COMPARE(wire.outputs(pid),QSet<QString>{"HEADLESS-1"});
        QTRY_COMPARE(QDBusReply<QString>(api.call("ScreenName")).value(),QString("HEADLESS-1"));
        manager.moveWindow(currentId(),900,80);
        QTRY_COMPARE(wire.outputs(pid),(QSet<QString>{"HEADLESS-1","HEADLESS-2"}));
        manager.moveWindow(currentId(),1030,80); // Dominant output changes, both remain entered.
        QTRY_COMPARE(first(manager,"Native Probe Outputs").value("x").toInt(),1030);
        scene.view.update();
        QTest::qWait(60);
        QCOMPARE(wire.outputs(pid),(QSet<QString>{"HEADLESS-1","HEADLESS-2"}));
        QCOMPARE(wire.unbalanced,0);
        manager.moveWindow(currentId(),1250,80);
        QTRY_COMPARE(wire.outputs(pid),QSet<QString>{"HEADLESS-2"});
        QTRY_COMPARE(QDBusReply<QString>(api.call("ScreenName")).value(),QString("HEADLESS-2"));
        // Ask for the *other* output explicitly. Geometry-based guessing cannot pass.
        QVERIFY(QDBusReply<bool>(api.call("FullScreenOn","HEADLESS-1")).value());
        QTRY_COMPARE(wire.lastFullscreen,QString("HEADLESS-1"));
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),1120);
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),760);
        QTRY_VERIFY(first(manager,"Native Probe Outputs").value("fullScreen").toBool());
        QTRY_COMPARE(wire.outputs(pid),QSet<QString>{"HEADLESS-1"});
        api.call("SetFullScreen",false);
        QTRY_VERIFY(!first(manager,"Native Probe Outputs").value("fullScreen").toBool());
        QVERIFY(QDBusReply<bool>(api.call("FullScreenOn","HEADLESS-2")).value());
        QTRY_COMPARE(wire.lastFullscreen,QString("HEADLESS-2"));
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),960);
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),600);
        QTRY_COMPARE(wire.outputs(pid),QSet<QString>{"HEADLESS-2"});
        QVERIFY(capture(scene.view,"real-output-selected-fullscreen.png"));
        QTRY_COMPARE(QDBusReply<QString>(api.call("ScreenName")).value(),QString("HEADLESS-2"));
        // Removing the original first output must remove its global, rather
        // than disguising it as the remaining connector or retaining a canvas.
        const auto secondary=DisplayLayout::create({outputs[1]},"HEADLESS-2",DisplayLayout::Mode::Extend);
        const auto primary=DisplayLayout::create({outputs[0]},"HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(secondary && primary);
        LineProcess late;
        late.process.setProcessEnvironment(scene.childEnvironment());
        late.process.start(QCoreApplication::applicationDirPath()+"/output-race-probe",{});
        QVERIFY(late.process.waitForStarted());
        QCOMPARE(late.next("announced"),QString("announced 2"));
        scene.manager->setDisplayLayout(*secondary);
        QTRY_COMPARE(screens().size(),1);
        QVERIFY(late.send("bind","bound 2 done 2"));
        QTRY_COMPARE(late.process.state(),QProcess::NotRunning);
        QCOMPARE(late.process.exitCode(),0);
        QTRY_COMPARE(screen("HEADLESS-2").value("x").toInt(),0);
        QCOMPARE(screen("HEADLESS-2").value("width").toInt(),960);
        QTRY_COMPARE(wire.outputs(pid),QSet<QString>{"HEADLESS-2"});
        scene.manager->setDisplayLayout(*primary); // Removes the requested fullscreen output too.
        QTRY_COMPARE(screen("HEADLESS-1").value("width").toInt(),1120);
        QTRY_COMPARE(screens().size(),1);
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),1120);
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),760);
        QTRY_COMPARE(wire.outputs(pid),QSet<QString>{"HEADLESS-1"});
        for(int cycle=0;cycle<3;++cycle) {
            scene.manager->setDisplayLayout(*layout);
            QTRY_COMPARE(screens().size(),2);
            scene.manager->setDisplayLayout(*primary);
            QTRY_COMPARE(screens().size(),1);
        }
        QCOMPARE(wire.unbalanced,0);
        if(!X11Bridge::helperPath().isEmpty()) QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        api.call("SetFullScreen",false);
        QTRY_VERIFY(!first(manager,"Native Probe Outputs").value("fullScreen").toBool());
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
        QTRY_COMPARE(manager.rowCount(),0);
        qInfo()<<"Client output observations and balanced wl_surface membership passed";
    }
    void initialFullscreenCanSelectTheSecondOutput()
    {
        NativeScene scene;
        OutputTrace wire(scene.compositor);
        QVERIFY(scene.show());
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY(ipc.startsWith("/tmp/platinum-headless."));
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const auto layout=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                                 {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        QTRY_COMPARE(([&]{const auto values=scene.compositor.outputs();return std::count_if(values.cbegin(),values.cend(),[](auto *output){return !output->property("platinumRetired").toBool();});})(),2);
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"OutputInitial","--screen=HEADLESS-2","--start-fullscreen"});
        QVERIFY(probe.waitForStarted());
        QDBusInterface api("org.frankenstein.NativeProbeOutputInitial","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        QTRY_COMPARE(wire.lastFullscreen,QString("HEADLESS-2"));
        QTRY_VERIFY(first(*scene.manager,"Native Probe OutputInitial").value("fullScreen").toBool());
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),960);
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),600);
        const auto framePosition=[&]{
            const auto id=first(*scene.manager,"Native Probe OutputInitial").value("id").toULongLong();
            auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
            return frame?frame->position():QPointF(-1,-1);
        };
        QTRY_COMPARE(framePosition(),QPointF(1120,0));
        QTRY_COMPARE(wire.outputs(pid_t(probe.processId())),QSet<QString>{"HEADLESS-2"});
        QCOMPARE(wire.unbalanced,0);
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void x11ApplicationsSeeBothMonitorsAndUseTheSecond()
    {
        // X11 programs (games, older tools) choose monitors through RandR, which the private X11
        // bridge derives from this compositor's per-monitor outputs.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        OutputTrace wire(scene.compositor);
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const auto layout=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                                 {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),12000);
        auto &manager=*scene.manager;
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) {
                qWarning()<<"X11 two-screen state"<<QJsonDocument::fromVariant(manager.snapshot()).toJson(QJsonDocument::Compact);
                capture(scene.view,"x11-two-screen-failure.png");
            }
        });
        // RandR as any X11 program sees it.
        QVERIFY2(QFile::exists("/usr/bin/xrandr"),"Needs xrandr (xorg-xrandr) to read the X11 monitors");
        const auto monitors=[&]{
            QProcess xrandr;
            xrandr.setProcessEnvironment(scene.childEnvironment());
            xrandr.start("/usr/bin/xrandr",{"--listmonitors"});
            return xrandr.waitForFinished(3000)?QString::fromUtf8(xrandr.readAllStandardOutput()):QString();
        };
        QTRY_VERIFY2_WITH_TIMEOUT(monitors().startsWith("Monitors: 2"),qPrintable(monitors()),8000);
        // "+0+0" and "+1120+0": the two monitors side by side, as the desktop arranges them. Just
        // after start-up the bridge briefly lists them as 0x0 at the origin. The physical size
        // is "-1" millimetres (unknown); X11 programs then assume the default DPI.
        const auto arranged=[](const QString &listed){
            return listed.contains(QRegularExpression(R"(\bHEADLESS-1 1120/-?\d+x760/-?\d+\+0\+0\b)")) &&
                   listed.contains(QRegularExpression(R"(\bHEADLESS-2 960/-?\d+x600/-?\d+\+1120\+0\b)"));
        };
        const bool settled=QTest::qWaitFor([&]{return arranged(monitors());},8000);
        qInfo().noquote()<<"X11 monitors:"<<monitors();
        QVERIFY2(settled,qPrintable(monitors()));

        QProcess probe;
        auto environment=scene.childEnvironment();
        environment.insert("QT_QPA_PLATFORM","xcb");
        probe.setProcessEnvironment(environment);
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"X11Screens"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11Screens").isEmpty(),10000);
        QDBusInterface api("org.frankenstein.NativeProbeX11Screens","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        const auto screens=[&]{return QJsonDocument::fromJson(QDBusReply<QString>(api.call("Screens")).value().toUtf8()).array();};
        QTRY_COMPARE(screens().size(),2);
        qInfo().noquote()<<"X11 client screens:"<<QJsonDocument(screens()).toJson(QJsonDocument::Compact);
        QString second;
        for(const auto &value:screens())
            if(value.toObject().value("x").toInt()==1120) second=value.toObject().value("name").toString();
        QVERIFY2(!second.isEmpty(),"No X11 screen at the second monitor's position");
        // An X11 program picks a monitor by moving its window onto it, then going full screen.
        // The bridge does not apply the move (the desktop places windows) but must honour it.
        api.call("MoveTo",1200,100);
        QTest::qWait(200);
        api.call("SetFullScreen",true);
        QTRY_VERIFY(first(manager,"Native Probe X11Screens").value("fullScreen").toBool());
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),960);
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),600);
        const auto id=first(manager,"Native Probe X11Screens").value("id").toULongLong();
        auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
        QVERIFY(frame);
        QTRY_COMPARE(frame->position(),QPointF(1120,0));
        LineProcess pointer;
        pointer.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver",{});
        QVERIFY(!pointer.next("driver-ready").isEmpty());
        QVERIFY(pointer.send("abs 1500 300 2080 760","ok"));
        QVERIFY(pointer.send("button 272 1","ok"));
        QVERIFY(pointer.send("button 272 0","ok"));
        QTRY_VERIFY(QDBusReply<int>(api.call("MousePresses")).value()>0);
        QVERIFY(capture(scene.view,"x11-second-monitor-fullscreen.png"));
        api.call("SetFullScreen",false);
        QTRY_VERIFY(!first(manager,"Native Probe X11Screens").value("fullScreen").toBool());
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void x11WindowStillTakesClicksAfterItsMonitorIsUnplugged()
    {
        // Lily Hewitt, 2026-11-18: Steam open on the dock's monitor, the laptop undocked: the
        // window came back to the laptop's screen but could not be clicked or moved.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const auto both=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                               {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                              "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(both);
        scene.manager->setDisplayLayout(*both);
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),12000);
        auto &manager=*scene.manager;
        QProcess probe;
        auto environment=scene.childEnvironment();
        environment.insert("QT_QPA_PLATFORM","xcb");
        probe.setProcessEnvironment(environment);
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"X11Undock"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11Undock").isEmpty(),10000);
        QDBusInterface api("org.frankenstein.NativeProbeX11Undock","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        const auto window=[&]{return first(manager,"Native Probe X11Undock");};
        const auto id=window().value("id").toULongLong();
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) {
                qWarning()<<"X11 undock state"<<QJsonDocument::fromVariant(manager.snapshot()).toJson(QJsonDocument::Compact);
                capture(scene.view,"x11-undock-failure.png");
            }
        });
        LineProcess pointer;
        pointer.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver",{});
        QVERIFY(!pointer.next("driver-ready").isEmpty());
        const auto clickInside=[&](int screenWidth,int screenHeight){
            const auto w=window();
            const int x=w.value("x").toInt()+w.value("width").toInt()/2, y=w.value("y").toInt()+27+w.value("height").toInt()/2;
            const int before=QDBusReply<int>(api.call("MousePresses")).value();
            if(!pointer.send(QString("abs %1 %2 %3 %4").arg(x).arg(y).arg(screenWidth).arg(screenHeight),"ok")) return false;
            if(!pointer.send("button 272 1","ok") || !pointer.send("button 272 0","ok")) return false;
            return QTest::qWaitFor([&]{return QDBusReply<int>(api.call("MousePresses")).value()>before;},4000);
        };
        // On the second monitor, it takes clicks.
        manager.moveWindow(id,1250,80);
        QTRY_COMPARE(window().value("x").toInt(),1250);
        QTest::qWait(300);
        QVERIFY2(clickInside(2080,760),"No click on the second monitor before unplugging");
        // The second monitor is unplugged: the window comes to the first, and still takes clicks.
        const auto single=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(single);
        manager.setDisplayLayout(*single);
        QTRY_VERIFY(window().value("x").toInt()+window().value("width").toInt()<=1120);
        QTest::qWait(500);
        qInfo().noquote()<<"After unplugging:"<<QJsonDocument::fromVariant(window()).toJson(QJsonDocument::Compact);
        QVERIFY(capture(scene.view,"x11-undocked.png"));
        QVERIFY2(clickInside(2080,760),"No click after the window's monitor was unplugged");
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void x11PrimaryMonitorIsTheMainDisplay()
    {
        // Wine and Proton open games on RandR's primary output. It is the main display (the one
        // with the menu bar), also after it changes, never the monitor of the window focused last.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const auto withMain=[](const QString &main){
            return DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                          {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                         main,DisplayLayout::Mode::Extend);
        };
        scene.manager->setDisplayLayout(*withMain("HEADLESS-2"));
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),12000);
        auto &manager=*scene.manager;
        QVERIFY2(QFile::exists("/usr/bin/xrandr"),"Needs xrandr (xorg-xrandr) to read the X11 monitors");
        const auto monitors=[&]{
            QProcess xrandr;
            xrandr.setProcessEnvironment(scene.childEnvironment());
            xrandr.start("/usr/bin/xrandr",{"--listmonitors"});
            return xrandr.waitForFinished(3000)?QString::fromUtf8(xrandr.readAllStandardOutput()):QString();
        };
        QTRY_VERIFY2_WITH_TIMEOUT(monitors().startsWith("Monitors: 2"),qPrintable(monitors()),8000);
        QProcess probe;
        auto environment=scene.childEnvironment();
        environment.insert("QT_QPA_PLATFORM","xcb");
        probe.setProcessEnvironment(environment);
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        // Each X11 window that comes forward makes the bridge check the primary output.
        const auto openAndClose=[&]{
            probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"X11Screens"});
            if(!probe.waitForStarted()) { qWarning()<<"X11 probe did not start"; return false; }
            if(!QTest::qWaitFor([&]{return !first(manager,"Native Probe X11Screens").isEmpty();},10000)) {
                qWarning()<<"X11 probe window did not appear"; return false;
            }
            QDBusInterface api("org.frankenstein.NativeProbeX11Screens","/Probe","org.frankenstein.NativeProbe");
            if(!QTest::qWaitFor([&]{return api.isValid();},3000)) { qWarning()<<"X11 probe has no D-Bus"; return false; }
            QTest::qWait(300);
            api.call("Finish");
            if(!QTest::qWaitFor([&]{return probe.state()==QProcess::NotRunning;},5000)) {
                qWarning()<<"X11 probe did not finish"; return false;
            }
            return true;
        };
        QVERIFY(openAndClose());
        QTRY_VERIFY2_WITH_TIMEOUT(monitors().contains(QRegularExpression(R"(\+\*HEADLESS-2\b)")),
                                  qPrintable(monitors()),5000);
        scene.manager->setDisplayLayout(*withMain("HEADLESS-1"));
        QVERIFY(openAndClose());
        QTRY_VERIFY2_WITH_TIMEOUT(monitors().contains(QRegularExpression(R"(\+\*HEADLESS-1\b)")),
                                  qPrintable(monitors()),5000);
        QVERIFY2(!monitors().contains("*HEADLESS-2"),qPrintable(monitors()));
    }
    void fullScreenWithoutAMonitorStaysOnTheWindowsMonitor()
    {
        // GTK, browsers' F11 and video players ask for full screen without naming a monitor:
        // the window must fill the monitor it is on, not jump to the main one.
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const auto layout=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                                 {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        auto &manager=*scene.manager;
        LineProcess probe;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath()+"/pointer-probe",{"--resizable"});
        QVERIFY(!probe.next("ready").isEmpty());
        QVariantMap window;
        QTRY_VERIFY(!(window=first(manager,"Pointer Probe")).isEmpty());
        const auto id=window.value("id").toULongLong();
        const auto frame=[&]{auto *item=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
                             return item?item->position():QPointF(-1,-1);};
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            qWarning()<<"Probe"<<probe.lines.join(" | ")<<"window"<<first(manager,"Pointer Probe");
            capture(scene.view,"fullscreen-null-output-failure.png");}});
        for(const auto &[x,screen,size] : {std::tuple{1250,QPointF(1120,0),QSize(960,600)},
                                           std::tuple{100,QPointF(0,0),QSize(1120,760)}}) {
            manager.moveWindow(id,x,80);
            QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),x);
            probe.skip();
            QVERIFY(probe.send("fullscreen on","fullscreen-set"));
            QTRY_VERIFY(first(manager,"Pointer Probe").value("fullScreen").toBool());
            QTRY_COMPARE(frame(),screen);
            QTest::qWait(100);
            // Every full-screen configure has this monitor's size: no interim jump to the other.
            const auto configures=probe.pending("configure");
            QVERIFY(!configures.isEmpty());
            for(const auto &line:configures)
                QVERIFY2(line==QString("configure %1 %2 fullscreen").arg(size.width()).arg(size.height()),
                         qPrintable(configures.join(" | ")));
            QVERIFY(capture(scene.view,QString("fullscreen-null-output-%1.png").arg(x)));
            probe.skip();
            QVERIFY(probe.send("fullscreen off","fullscreen-set"));
            QTRY_VERIFY(!first(manager,"Pointer Probe").value("fullScreen").toBool());
            // Qt restores the windowed position when the app acknowledges the normal size; let
            // that land before the next move (a person cannot move it that quickly).
            QVERIFY(!probe.next("configure 320 240").isEmpty());
            QTest::qWait(150);
            QTRY_COMPARE(frame().x(),qreal(x));
        }
        probe.process.write("quit\n");
        QVERIFY(probe.process.waitForFinished(3000));
    }
    void expandingUsesTheMonitorItWasAskedOn()
    {
        // Lily Hewitt, 2026-11-15: an app moved to the second monitor and maximized (double-clicking
        // its own title bar asks for that) must grow on that monitor, not on the main one.
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const auto layout=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                                 {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        auto &manager=*scene.manager;
        LineProcess probe;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath()+"/pointer-probe",{"--resizable"});
        QVERIFY(!probe.next("ready").isEmpty());
        QVariantMap window;
        QTRY_VERIFY(!(window=first(manager,"Pointer Probe")).isEmpty());
        const auto id=window.value("id").toULongLong();
        const auto frame=[&]{auto *item=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
                             return item?QRectF(item->position(),item->size()):QRectF();};
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            qWarning()<<"Probe"<<probe.lines.join(" | ")<<"window"<<first(manager,"Pointer Probe")<<"frame"<<frame();
            capture(scene.view,"maximize-second-monitor-failure.png");}});
        const QRectF second(1120,0,960,600);
        manager.moveWindow(id,1250,80);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),1250);
        probe.skip();
        QVERIFY(probe.send("maximize on","maximize-set"));
        QVERIFY(!probe.next("configure").isEmpty());
        QTest::qWait(300);
        // Every configure fits the second monitor, and the window is still on it.
        for(const auto &line:probe.lines.filter(QRegularExpression("^configure "))) {
            const auto parts=line.split(' ');
            QVERIFY2(parts.size()>=3 && parts.at(1).toInt()<=960 && parts.at(2).toInt()<=600,qPrintable(line));
        }
        QTRY_VERIFY2(second.contains(frame().center()),qPrintable(QString("frame %1,%2 %3x%4").arg(frame().x())
                     .arg(frame().y()).arg(frame().width()).arg(frame().height())));
        QVERIFY(capture(scene.view,"maximize-second-monitor.png"));
        probe.skip();
        QVERIFY(probe.send("maximize off","maximize-set"));
        QTest::qWait(300);
        QTRY_VERIFY(second.contains(frame().center()));
        // Platinum's title bar (a double-click, then a third click) fills the screen the click was on,
        // even with most of the window still on the other one: here 270 of its 320 px are on the main.
        manager.moveWindow(id,850,80);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),850);
        manager.fillScreen(id,QPointF(1150,90));
        // Every screen has its own menu bar now, so a fill starts below it on the second too.
        const QPointF secondFill(second.x(),second.y()+platinumMenuBarHeight);
        QTRY_COMPARE(frame().topLeft(),secondFill);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),960);
        QVERIFY(capture(scene.view,"fill-second-monitor.png"));
        manager.fillScreen(id,QPointF(1150,90)); // Again: back where it was.
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),850);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),320);
        // Without a click position (as before), the screen holding most of the window.
        manager.fillScreen(id);
        QTRY_COMPARE(frame().topLeft(),QPointF(0,platinumMenuBarHeight));
        manager.fillScreen(id);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),850);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),320);
        // Filled on the main monitor, dragged to the second and right-clicked there: it fills the
        // second (Lily Hewitt, 2026-11-17: it went back to the main), and a second click puts it
        // back at its size on the second, where it was on the main, kept on the screen.
        manager.fillScreen(id);
        QTRY_COMPARE(frame().topLeft(),QPointF(0,platinumMenuBarHeight));
        manager.moveWindow(id,1200,40);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),1200);
        manager.fillScreen(id,QPointF(1300,50));
        QTRY_COMPARE(frame().topLeft(),secondFill);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),960);
        manager.fillScreen(id,QPointF(1300,50));
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),320);
        QTRY_VERIFY(second.contains(frame()));
        QCOMPARE(frame().y(),qreal(80)); // As far below the second's menu bar as it was below the main's.
        manager.moveWindow(id,850,80);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),850);
        // The zoom box the same way: zoomed for the screen it was clicked on, moved fully onto it.
        manager.zoom(id,QPointF(1150,90));
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),850);
        QTRY_VERIFY(second.contains(frame()));
        manager.zoom(id,QPointF(1150,90));
        QTRY_COMPARE(first(manager,"Pointer Probe").value("x").toInt(),850);
        QTRY_COMPARE(first(manager,"Pointer Probe").value("width").toInt(),320);
        probe.process.write("quit\n");
        QVERIFY(probe.process.waitForFinished(3000));
    }
    void popupMenusStayOnTheirMonitor()
    {
        // A menu opened near a monitor's edge must be flipped or slid onto that monitor. Monitor
        // two is shorter (600) than the spanning desktop (760): spilling below 600 would put the
        // menu where no screen shows it.
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg",{"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE(scene.view.size(),QSize(2080,760));
        const QRect first_screen(0,0,1120,760), second_screen(1120,0,960,600);
        const auto layout=DisplayLayout::create({{"HEADLESS-1",first_screen,1.5,"normal"},
                                                 {"HEADLESS-2",second_screen,2,"90"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        auto &manager=*scene.manager;
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Popups"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Popups").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbePopups","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        const auto id=first(manager,"Native Probe Popups").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        QVERIFY(client);
        const auto menuRect=[&]{
            const auto popups=popupItems(client);
            return popups.size()==1 && popups.first()->surface() && popups.first()->surface()->hasContent()
                       ? popups.first()->mapRectToScene(popups.first()->boundingRect()) : QRectF();
        };
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            qWarning()<<"Popup rect"<<menuRect()<<"window"<<first(manager,"Native Probe Popups");
            capture(scene.view,"popup-monitor-failure.png");}});
        // Popups need a recent input serial (a real click), as when a user opens a menu.
        LineProcess pointer;
        pointer.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver",{});
        QVERIFY(!pointer.next("driver-ready").isEmpty());
        const auto clickWindow=[&]{
            const auto window=first(manager,"Native Probe Popups");
            const auto x=window.value("x").toInt()+180, y=window.value("y").toInt()+140;
            return pointer.send(QString("abs %1 %2 2080 760").arg(x).arg(y),"ok") &&
                   pointer.send("button 272 1","ok") && pointer.send("button 272 0","ok");
        };
        // Bottom-right corner of monitor two: the menu would cross both its right and bottom edges.
        manager.moveWindow(id,2080-370,600-250);
        manager.activate(id);
        QTRY_VERIFY(first(manager,"Native Probe Popups").value("active").toBool());
        QVERIFY(clickWindow());
        QTRY_VERIFY(QDBusReply<int>(api.call("MousePresses")).value()>0);
        api.call("ShowFileMenuAt",350,220);
        QTRY_VERIFY(!menuRect().isEmpty());
        QTest::qWait(150);
        qInfo()<<"Menu near monitor two's corner:"<<menuRect();
        QVERIFY2(QRectF(second_screen).contains(menuRect()),qPrintable(QString("menu %1,%2 %3x%4 is not on monitor two")
                     .arg(menuRect().x()).arg(menuRect().y()).arg(menuRect().width()).arg(menuRect().height())));
        QVERIFY(capture(scene.view,"popup-on-monitor-two.png"));
        api.call("HideFileMenu");
        QTRY_VERIFY(menuRect().isEmpty());
        // Monitor one's right edge, next to monitor two: the menu stays on monitor one.
        manager.moveWindow(id,1120-370,100);
        QTRY_COMPARE(first(manager,"Native Probe Popups").value("x").toInt(),1120-370);
        // As before the first click: closing the menu can leave the desktop active, and a click on an
        // inactive window only brings it forward (Mac OS 9), so the client would not see it (gates 38b/38c).
        manager.activate(id);
        QTRY_VERIFY(first(manager,"Native Probe Popups").value("active").toBool());
        const auto presses=QDBusReply<int>(api.call("MousePresses")).value();
        // The move reaches the screen a frame later; a click sent before then lands on the desktop
        // where the window was. This test is about the menu's place, so click again until it counts.
        bool pressed=false;
        for(int attempt=0;attempt<4 && !pressed;++attempt){
            QVERIFY(clickWindow());
            pressed=QTest::qWaitFor([&]{return QDBusReply<int>(api.call("MousePresses")).value()>presses;},1500);
        }
        QVERIFY(pressed);
        api.call("ShowFileMenuAt",350,30);
        QTRY_VERIFY(!menuRect().isEmpty());
        QTest::qWait(150);
        qInfo()<<"Menu at monitor one's right edge:"<<menuRect();
        QVERIFY2(QRectF(first_screen).contains(menuRect()),qPrintable(QString("menu %1,%2 %3x%4 is not on monitor one")
                     .arg(menuRect().x()).arg(menuRect().y()).arg(menuRect().width()).arg(menuRect().height())));
        api.call("HideFileMenu");
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void mirrorTouchPreservesHostCoordinatesAndContactMetadata()
    {
        // A numeric contract, independent of the native-client round trip: the
        // fitted copy is half size at (0,150), canonical source begins at (500,0).
        QQuickView window;
        window.resize(1300,600);
        const auto layout = DisplayLayout::create({{"copy",{0,0,400,600},1,"normal"},
                                                   {"source",{500,0,800,600},1,"normal"}},
                                                  "source", DisplayLayout::Mode::Mirror);
        QVERIFY(layout);
        ObservedMirrorTouch observed;
        // This numeric contract intercepts delivery; actual QPA -> Quick ->
        // nested application behavior is covered by the two native rows below.
        observed.consume = true;
        window.installEventFilter(&observed);
        const auto unobserve = qScopeGuard([&] { window.removeEventFilter(&observed); });
        MirrorTouch router(&window);
        QVERIFY(router.setLayout(*layout));
        auto *device = QTest::createTouchDevice();
        const auto point = [&](QEventPoint::State state, QPointF at, ulong time) {
            auto p = QMutableEventPoint::withTimeStamp(time, 7, state, at, at, window.mapToGlobal(at));
            QMutableEventPoint::setDevice(p, device);
            QMutableEventPoint::setPressure(p, 0.42);
            QMutableEventPoint::setRotation(p, 17);
            QMutableEventPoint::setEllipseDiameters(p, {8,4});
            QMutableEventPoint::setVelocity(p, {3,4});
            QMutableEventPoint::setUniqueId(p, QPointingDeviceUniqueId::fromNumericId(42));
            return p;
        };
        const auto original = point(QEventPoint::Pressed, {60,200}, 1234);
        QTouchEvent down(QEvent::TouchBegin, device, Qt::ShiftModifier, {original});
        down.setTimestamp(1234);
        QCoreApplication::sendEvent(&window, &down);
        QCOMPARE(observed.events.size(), size_t(1));
        const auto &mapped = observed.events.back()->points().first();
        QCOMPARE(mapped.id(), 7);
        QCOMPARE(mapped.scenePosition(), QPointF(620,100));
        QCOMPARE(mapped.position(), QPointF(620,100));
        QCOMPARE(mapped.globalPosition(), window.mapToGlobal(QPointF(620,100)));
        QCOMPARE(mapped.pressure(), 0.42);
        QCOMPARE(mapped.rotation(), qreal(17));
        QCOMPARE(mapped.ellipseDiameters(), QSizeF(16,8));
        QCOMPARE(mapped.velocity(), QVector2D(6,8));
        QCOMPARE(mapped.uniqueId().numericId(), qint64(42));
        QCOMPARE(observed.events.back()->modifiers(), Qt::ShiftModifier);
        QCOMPARE(observed.events.back()->timestamp(), ulong(1234));
        QCOMPARE(mapped.timestamp(), ulong(1234));
        // Positions of both the shared source point and the actual host event
        // remain physical; accepting the filtered event may change acceptance.
        QCOMPARE(original.position(), QPointF(60,200));
        QCOMPARE(original.scenePosition(), QPointF(60,200));
        QCOMPARE(down.points().first().scenePosition(), QPointF(60,200));
        QCOMPARE(down.points().first().ellipseDiameters(), QSizeF(8,4));
        QTouchEvent moved(QEvent::TouchUpdate, device, Qt::ShiftModifier,
                          {point(QEventPoint::Updated, {80,220}, 1250)});
        moved.setTimestamp(1250);
        QCoreApplication::sendEvent(&window, &moved);
        QCOMPARE(observed.events.back()->points().first().scenePosition(), QPointF(660,140));
        QCOMPARE(observed.events.back()->points().first().scenePressPosition(), QPointF(620,100));
        QCOMPARE(observed.events.back()->points().first().sceneLastPosition(), QPointF(620,100));
        QTouchEvent cancelled(QEvent::TouchCancel, device);
        cancelled.setTimestamp(1260);
        QCoreApplication::sendEvent(&window, &cancelled);
        QCOMPARE(observed.events.back()->type(), QEvent::TouchCancel);
        QCOMPARE(observed.events.back()->timestamp(), ulong(1260));
        QVERIFY(!router.hasActiveContacts());
        const auto afterCancel = observed.events.size();
        QCoreApplication::sendEvent(&window, &moved); // Late update cannot recreate a press.
        QCOMPARE(observed.events.size(), afterCancel);
        QTouchEvent up(QEvent::TouchEnd, device, {}, {point(QEventPoint::Released, {80,220}, 1270)});
        QCoreApplication::sendEvent(&window, &up);
        QCOMPARE(observed.events.size(), afterCancel);
        QTouchEvent gap(QEvent::TouchBegin, device, {}, {point(QEventPoint::Pressed, {450,100}, 1280)});
        QCoreApplication::sendEvent(&window, &gap);
        QCoreApplication::sendEvent(&window, &moved);
        QCoreApplication::sendEvent(&window, &up);
        QCOMPARE(observed.events.size(), afterCancel);
        QVERIFY(!router.hasActiveContacts());
        // The source's far edge is half-open too: x=1300 cannot target content.
        QTouchEvent edge(QEvent::TouchBegin, device, {}, {point(QEventPoint::Pressed, {1300,100}, 1300)});
        QCoreApplication::sendEvent(&window, &edge);
        QCoreApplication::sendEvent(&window, &up);
        QCOMPARE(observed.events.size(), afterCancel);
    }
    void mirrorTouchesReachApplicationsAndShellFromEitherPicture_data()
    {
        QTest::addColumn<bool>("rightPrimary");
        QTest::newRow("source left") << false;
        QTest::newRow("source right") << true;
    }
    void mirrorTouchesReachApplicationsAndShellFromEitherPicture()
    {
        QFETCH(bool, rightPrimary);
        const auto ipc = qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."), "Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s", ipc, QString("[pid=%1] fullscreen enable global")
                                                    .arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(), 0);
        QTRY_COMPARE(scene.view.size(), QSize(2080,760));
        const QVector<DisplayOutput> outputs{{"HEADLESS-1", {0,0,1120,760}, 1.5, "normal"},
                                             {"HEADLESS-2", {1120,0,960,600}, 2, "90"}};
        const auto primary = rightPrimary ? QString("HEADLESS-2") : QString("HEADLESS-1");
        const auto layout = DisplayLayout::create(outputs, primary, DisplayLayout::Mode::Mirror);
        const auto extended = DisplayLayout::create(outputs, primary, DisplayLayout::Mode::Extend);
        const auto replacement = DisplayLayout::create(outputs, rightPrimary ? "HEADLESS-1" : "HEADLESS-2",
                                                        DisplayLayout::Mode::Mirror);
        QVERIFY(layout && extended && replacement);
        auto &manager = *scene.manager;
        manager.setDisplayLayout(*extended); // Keep the canonical source's real host origin.
        const QRectF source = rightPrimary ? outputs[1].logical : outputs[0].logical;
        const auto picture = layout->mirrorPicture(rightPrimary ? "HEADLESS-1" : "HEADLESS-2");
        QQmlComponent component(scene.view.engine());
        component.setData("import QtQuick\nShaderEffectSource { live:true; recursive:false; smooth:true }", QUrl());
        std::unique_ptr<QObject> mirror(component.create());
        QVERIFY2(mirror, qPrintable(component.errorString()));
        auto *copy = qobject_cast<QQuickItem *>(mirror.get());
        QVERIFY(copy);
        copy->setParentItem(scene.view.contentItem());
        copy->setPosition(picture.topLeft()); copy->setSize(picture.size()); copy->setZ(1000000);
        QVERIFY(copy->setProperty("sourceItem", QVariant::fromValue(scene.view.rootObject())));
        QVERIFY(copy->setProperty("sourceRect", source));
        ObservedMirrorTouch observed;
        scene.view.installEventFilter(&observed);
        const auto unobserve = qScopeGuard([&] { scene.view.removeEventFilter(&observed); });
        MirrorTouch touch(&scene.view);
        QVERIFY(!touch.setLayout(*extended));
        QVERIFY(touch.setLayout(*layout));
        auto *device = QTest::createTouchDevice();
        const auto onCopy = [&](QPointF at) {
            return picture.topLeft() + (at - source.topLeft()) * (picture.width() / source.width());
        };
        auto *host = manager.findChild<HostPointer *>();
        QVERIFY(host && host->available());
        host->setDesktopRegion(QRegion(source.toRect()));
        const auto unconfine = qScopeGuard([&] { host->setDesktopRegion({}); });
        LineProcess probe, driver;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QVERIFY(!probe.next("ready").isEmpty());
        QTRY_VERIFY(!first(manager, "Pointer Probe").isEmpty());
        const auto id = first(manager, "Pointer Probe").value("id").toULongLong();
        manager.moveWindow(id, source.x() + 250, 160);
        manager.activate(id);
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        const auto at = client->mapToScene(client->mapFromSurface({100,80}));
        const auto to = client->mapToScene(client->mapFromSurface({140,110}));
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        QVERIFY(driver.send(QString("abs %1 %2 2080 760").arg(qRound(at.x())).arg(qRound(at.y())), "ok"));
        QTRY_VERIFY(host->desktopConfinementEngaged());
        const auto near = [](const QString &line, QPointF expected) {
            const auto fields = line.split(' ');
            return fields.size() == 4 && qAbs(fields[2].toDouble() - expected.x()) < 2 &&
                                        qAbs(fields[3].toDouble() - expected.y()) < 2;
        };
        for (bool copied : {false, true}) {
            const auto downAt = copied ? onCopy(at) : at;
            const auto moveTo = copied ? onCopy(to) : to;
            QTest::touchEvent(&scene.view, device).press(0, downAt.toPoint(), &scene.view);
            QVERIFY2(near(probe.next("touch-down"), {100,80}), qPrintable(probe.lines.join(" | ")));
            QVERIFY(touch.hasActiveContacts());
            QVERIFY(!touch.setLayout(*replacement)); // Cannot remap a held contact.
            QTest::touchEvent(&scene.view, device).move(0, moveTo.toPoint(), &scene.view);
            QVERIFY2(near(probe.next("touch-motion"), {140,110}), qPrintable(probe.lines.join(" | ")));
            const auto &point = observed.events.back()->points().first();
            QVERIFY(QLineF(point.scenePosition(), to).length() < 2);
            QVERIFY(QLineF(point.scenePressPosition(), at).length() < 2);
            QVERIFY(QLineF(point.sceneLastPosition(), at).length() < 2);
            QCOMPARE(observed.events.back()->pointingDevice(), device);
            QTest::touchEvent(&scene.view, device).release(0, moveTo.toPoint(), &scene.view);
            QVERIFY(!probe.next("touch-up").isEmpty());
            QVERIFY(!touch.hasActiveContacts());
        }
        // Press in a letterbox, then enter the picture: never become a late press.
        const QPoint margin = rightPrimary ? QPoint(500,5) : QPoint(1125,250);
        const auto count = observed.events.size();
        QTest::touchEvent(&scene.view, device).press(0, margin, &scene.view);
        QTest::touchEvent(&scene.view, device).move(0, onCopy(at).toPoint(), &scene.view);
        QTest::touchEvent(&scene.view, device).release(0, onCopy(at).toPoint(), &scene.view);
        QCOMPARE(observed.events.size(), count);
        QVERIFY(!touch.hasActiveContacts());
        // A second contact may enter while a rejected one remains held. The
        // accepted stream begins/ends independently of the raw device's phases.
        QTest::touchEvent(&scene.view, device).press(0, margin, &scene.view);
        QTest::touchEvent(&scene.view, device).stationary(0).press(1, onCopy(at).toPoint(), &scene.view);
        QVERIFY2(near(probe.next("touch-down"), {100,80}), qPrintable(probe.lines.join(" | ")));
        QCOMPARE(observed.events.back()->type(), QEvent::TouchBegin);
        QCOMPARE(observed.events.back()->points().size(), 1);
        QCOMPARE(observed.events.back()->points().first().id(), 1);
        QTest::touchEvent(&scene.view, device).stationary(0).release(1, onCopy(at).toPoint(), &scene.view);
        QVERIFY(!probe.next("touch-up").isEmpty());
        QCOMPARE(observed.events.back()->type(), QEvent::TouchEnd);
        QVERIFY(!touch.hasActiveContacts());
        const auto onlyRejected = observed.events.size();
        QTest::touchEvent(&scene.view, device).release(0, margin, &scene.view);
        QCOMPARE(observed.events.size(), onlyRejected);
        // A drag keeps its initial picture mapping even after crossing to the other screen.
        QTest::touchEvent(&scene.view, device).press(0, onCopy(at).toPoint(), &scene.view);
        QVERIFY(!probe.next("touch-down").isEmpty());
        QTest::touchEvent(&scene.view, device).move(0, at.toPoint(), &scene.view);
        const auto pinned = observed.events.back()->points().first().scenePosition();
        QVERIFY(QLineF(pinned, at).length() > 100); // No coordinate jump into the other copy.
        QVERIFY(pinned.x() >= source.left() && pinned.x() < source.right());
        QVERIFY(pinned.y() >= source.top() && pinned.y() < source.bottom());
        QVERIFY2(near(probe.next("touch-motion"), client->mapToSurface(client->mapFromScene(pinned))),
                 qPrintable(probe.lines.join(" | ")));
        QVERIFY(touch.cancel());
        QVERIFY(!probe.next("touch-cancel").isEmpty());
        QVERIFY(!touch.hasActiveContacts());
        QVERIFY(touch.setLayout(*replacement)); // The old held contact stays a tombstone.
        const auto afterCancel = observed.events.size();
        QTest::touchEvent(&scene.view, device).move(0, onCopy(to).toPoint(), &scene.view);
        QTest::touchEvent(&scene.view, device).release(0, onCopy(to).toPoint(), &scene.view);
        QCOMPARE(observed.events.size(), afterCancel);
        QVERIFY(touch.setLayout(*layout));
        // Separate fingers may use different physical pictures simultaneously.
        QTest::touchEvent(&scene.view, device).press(0, at.toPoint(), &scene.view)
                                             .press(1, onCopy(to).toPoint(), &scene.view);
        const auto down0 = probe.next("touch-down"); const auto down1 = probe.next("touch-down");
        QVERIFY2(near(down0, {100,80}) && near(down1, {140,110}), qPrintable(probe.lines.join(" | ")));
        QCOMPARE(observed.events.back()->points().size(), 2);
        QCOMPARE(observed.events.back()->points()[0].id(), 0);
        QCOMPARE(observed.events.back()->points()[1].id(), 1);
        QTest::touchEvent(&scene.view, device).stationary(0).move(1, onCopy(at).toPoint(), &scene.view);
        QVERIFY2(near(probe.next("touch-motion"), {100,80}), qPrintable(probe.lines.join(" | ")));
        QVERIFY(QLineF(observed.events.back()->points()[0].scenePosition(), at).length() < 2);
        QVERIFY(QLineF(observed.events.back()->points()[1].sceneLastPosition(), to).length() < 2);
        QTest::touchEvent(&scene.view, device).release(0, at.toPoint(), &scene.view)
                                             .stationary(1);
        QVERIFY(!probe.next("touch-up").isEmpty());
        QVERIFY(touch.hasActiveContacts());
        QTest::touchEvent(&scene.view, device).release(1, onCopy(at).toPoint(), &scene.view);
        QVERIFY(!probe.next("touch-up").isEmpty());
        QVERIFY(!touch.hasActiveContacts());
        // A mouse-only shell control must also work: Quick synthesizes its own
        // mouse event from the mapped touch, rather than the original host touch.
        QQmlComponent buttonComponent(scene.view.engine());
        buttonComponent.setData("import QtQuick\nRectangle { width:100; height:50; color:'silver'; "
            "property int clicks:0; MouseArea { anchors.fill:parent; onClicked:parent.clicks++ } }", QUrl());
        std::unique_ptr<QObject> button(buttonComponent.create());
        QVERIFY2(button, qPrintable(buttonComponent.errorString()));
        auto *buttonItem = qobject_cast<QQuickItem *>(button.get());
        QVERIFY(buttonItem);
        buttonItem->setParentItem(scene.view.rootObject());
        buttonItem->setPosition(source.topLeft() + QPointF(40,50));
        buttonItem->setZ(1000001);
        const auto buttonAt = buttonItem->mapToScene(QPointF(50,25));
        for (bool copied : {false, true}) {
            const auto location = (copied ? onCopy(buttonAt) : buttonAt).toPoint();
            QTest::touchEvent(&scene.view, device).press(0, location, &scene.view);
            QTest::touchEvent(&scene.view, device).release(0, location, &scene.view);
            QTRY_COMPARE(button->property("clicks").toInt(), copied ? 2 : 1);
        }
        // Cancelling a held shell button must release Quick's synthesized mouse
        // grab without clicking it, and a later touch must still work normally.
        QTest::touchEvent(&scene.view, device).press(0, onCopy(buttonAt).toPoint(), &scene.view);
        QVERIFY(touch.cancel());
        QTest::touchEvent(&scene.view, device).release(0, onCopy(buttonAt).toPoint(), &scene.view);
        QCOMPARE(button->property("clicks").toInt(), 2);
        QTest::touchEvent(&scene.view, device).press(0, onCopy(buttonAt).toPoint(), &scene.view);
        QTest::touchEvent(&scene.view, device).release(0, onCopy(buttonAt).toPoint(), &scene.view);
        QTRY_COMPARE(button->property("clicks").toInt(), 3);
        QVERIFY(host->desktopConfinementEngaged()); // Touch never became another pointer owner.
        QVERIFY(!host->engaged());
        QVERIFY(capture(scene.view, rightPrimary ? "mirror-touch-source-right.png" : "mirror-touch-source-left.png"));
        driver.process.write("quit\n");
        QTRY_COMPARE(driver.process.state(), QProcess::NotRunning);
        probe.process.write("quit\n");
        QTRY_COMPARE(probe.process.state(), QProcess::NotRunning);
    }
    void mirrorCopiesClientCursorAndTracksCanonicalPointer_data()
    {
        QTest::addColumn<bool>("rightPrimary");
        QTest::newRow("source left") << false;
        QTest::newRow("source right") << true;
    }
    void mirrorCopiesClientCursorAndTracksCanonicalPointer()
    {
        QFETCH(bool, rightPrimary);
        const auto ipc = qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."), "Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s", ipc, QString("[pid=%1] fullscreen enable global")
                                                    .arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(), 0);
        QTRY_COMPARE(scene.view.size(), QSize(2080, 760));
        const QVector<DisplayOutput> outputs{{"HEADLESS-1", {0,0,1120,760}, 1.5, "normal"},
                                             {"HEADLESS-2", {1120,0,960,600}, 2, "90"}};
        const QString primary = rightPrimary ? "HEADLESS-2" : "HEADLESS-1";
        const auto layout = DisplayLayout::create(outputs, primary, DisplayLayout::Mode::Extend);
        const auto mirrored = DisplayLayout::create(outputs, primary, DisplayLayout::Mode::Mirror);
        QVERIFY(layout && mirrored);
        auto &manager = *scene.manager;
        manager.setDisplayLayout(*layout);
        const QRectF domain = rightPrimary ? outputs[1].logical : outputs[0].logical;
        const auto picture = mirrored->mirrorPicture(rightPrimary ? "HEADLESS-1" : "HEADLESS-2");
        QQmlComponent component(scene.view.engine());
        component.setData("import QtQuick\nShaderEffectSource { live:true; recursive:false; smooth:true }", QUrl());
        std::unique_ptr<QObject> mirror(component.create());
        QVERIFY2(mirror, qPrintable(component.errorString()));
        auto *copy = qobject_cast<QQuickItem *>(mirror.get());
        QVERIFY(copy);
        copy->setParentItem(scene.view.contentItem());
        copy->setPosition(picture.topLeft());
        copy->setSize(picture.size());
        copy->setZ(1000000);
        QVERIFY(copy->setProperty("sourceItem", QVariant::fromValue(scene.view.rootObject())));
        QVERIFY(copy->setProperty("sourceRect", domain));
        MirrorCursor cursor(&scene.compositor, &scene.view, scene.view.contentItem());
        cursor.setZ(1000001);
        cursor.setMapping(domain, picture);
        QVERIFY(!cursor.cursorPresented());
        auto *host = manager.findChild<HostPointer *>();
        QVERIFY(host && host->available());
        host->setDesktopRegion(QRegion(domain.toRect()));
        const auto release = qScopeGuard([&] { host->setDesktopRegion({}); });
        LineProcess probe, driver;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QVERIFY(!probe.next("ready").isEmpty());
        QTRY_VERIFY(!first(manager, "Pointer Probe").isEmpty());
        const auto id = first(manager, "Pointer Probe").value("id").toULongLong();
        manager.moveWindow(id, domain.x() + 250, 160);
        manager.activate(id);
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        QPoint current;
        const auto move = [&](QPointF point) {
            current = client->mapToScene(client->mapFromSurface(point)).toPoint();
            return driver.send(QString("abs %1 %2 2080 760").arg(current.x()).arg(current.y()), "ok");
        };
        QVERIFY(move({100,100}));
        QVERIFY(!probe.next("enter").isEmpty());
        QTRY_VERIFY(host->desktopConfinementEngaged());
        QTRY_VERIFY(cursor.cursorPresented());
        QVERIFY(probe.send("cursor show", "cursor-set"));
        QTRY_COMPARE(cursor.presentedCursor().shape(), Qt::BitmapCursor);
        QCOMPARE(cursor.presentedCursor().hotSpot(), QPoint(3,4));
        const qreal scale = picture.width() / domain.width();
        const auto positioned = [&] {
            const auto expected = picture.topLeft() + (QPointF(current) - domain.topLeft() - QPointF(3,4)) * scale;
            const auto bounds = cursor.cursorSceneRect();
            return QLineF(bounds.topLeft(), expected).length() < 1 &&
                qAbs(bounds.width() - 16 * scale) < 0.01 && qAbs(bounds.height() - 16 * scale) < 0.01;
        };
        QTRY_VERIFY(positioned());
        const auto pixel = [&] {
            const auto frame = scene.view.grabWindow();
            if (frame.isNull()) return QColor();
            const auto sample = cursor.cursorSceneRect().center() * frame.devicePixelRatio();
            return frame.pixelColor(sample.toPoint());
        };
        QTRY_COMPARE(pixel(), QColor(Qt::red));
        QVERIFY(move({200,140}));
        QVERIFY(!probe.next("motion").isEmpty());
        QTRY_VERIFY(positioned());
        QTRY_COMPARE(pixel(), QColor(Qt::red));
        // Commit a new cursor buffer without another set_cursor request. Both the native
        // cursor cache and its mirror must redraw, preserving the existing hotspot.
        QVERIFY(probe.send("cursor green", "cursor-updated"));
        QTRY_COMPARE(pixel(), QColor(Qt::green));
        QTRY_VERIFY(positioned());
        QVERIFY(capture(scene.view, rightPrimary ? "mirror-cursor-source-right.png" : "mirror-cursor-source-left.png"));

        QVERIFY(probe.send("lock persistent", "requested"));
        QVERIFY(!probe.next("locked").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured());
        QVERIFY(probe.send("cursor hide", "cursor-set"));
        QTRY_VERIFY(!cursor.cursorPresented());
        QTRY_COMPARE(cursor.presentedCursor().shape(), Qt::BlankCursor);
        QVERIFY(pixel() != QColor(Qt::green));
        pointerReleaseChord(&scene.view);
        QVERIFY(!probe.next("unlocked").isEmpty());
        QTRY_VERIFY(host->desktopConfinementEngaged());
        QVERIFY(probe.send("cursor show", "cursor-set"));
        QTRY_VERIFY(cursor.cursorPresented());
        QTRY_COMPARE(pixel(), QColor(Qt::green));
        // Invalid/non-uniform fit mappings hide the overlay rather than painting an
        // apparently valid cursor at a misleading position.
        cursor.setMapping(domain, QRectF(picture.topLeft(), QSizeF(100,100)));
        QVERIFY(!cursor.cursorPresented());
        cursor.setMapping(domain, picture);
        QTRY_VERIFY(cursor.cursorPresented());
        QTRY_COMPARE(pixel(), QColor(Qt::green));
        QVERIFY(probe.send("drop", "dropped"));
        driver.process.write("quit\n");
        QVERIFY(driver.process.waitForFinished(3000));
        probe.process.write("quit\n");
        QTRY_COMPARE(probe.process.state(), QProcess::NotRunning);
    }

    void mirrorPointerStaysInOneDesktopAndRestoresAfterClientCapture_data()
    {
        QTest::addColumn<QRect>("domain");
        QTest::newRow("primary left") << QRect(0, 0, 1120, 760);
        QTest::newRow("primary right") << QRect(1120, 0, 960, 600);
    }
    void mirrorPointerStaysInOneDesktopAndRestoresAfterClientCapture()
    {
        QFETCH(QRect, domain);
        const auto ipc = qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."), "Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s", ipc, QString("[pid=%1] fullscreen enable global")
                                                    .arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(), 0);
        QTRY_COMPARE(scene.view.size(), QSize(2080, 760));
        auto &manager = *scene.manager;
        auto *host = manager.findChild<HostPointer *>();
        QVERIFY(host && host->available());
        // This is the input boundary for one mirrored desktop, not production Mirror wiring.
        // Configure it before the host pointer device exists, so late capability attachment
        // must restore it too. No second constraints object may compete with the game path.
        host->setDesktopRegion(QRegion(domain));
        const auto restore = qScopeGuard([&] { host->setDesktopRegion({}); });
        ObservedHostPointer observed;
        scene.view.installEventFilter(&observed);
        const auto unwatch = qScopeGuard([&] { scene.view.removeEventFilter(&observed); });
        LineProcess probe, driver;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QVERIFY(!probe.next("ready").isEmpty());
        QTRY_VERIFY(!first(manager, "Pointer Probe").isEmpty());
        const auto id = first(manager, "Pointer Probe").value("id").toULongLong();
        manager.moveWindow(id, domain.x() + 300, 200);
        manager.activate(id);
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        const auto moveInside = [&] {
            const auto point = client->mapToScene(client->mapFromSurface({60, 60})).toPoint();
            return driver.send(QString("abs %1 %2 2080 760").arg(point.x()).arg(point.y()), "ok");
        };
        QVERIFY(moveInside());
        QVERIFY(!probe.next("enter").isEmpty());
        QTRY_VERIFY(host->desktopConfinementEngaged());
        QVERIFY(!host->engaged());
        QVERIFY(!manager.pointerCaptured()); // Desktop policy is not an application capture.
        const int otherMonitorX = domain.x() == 0 ? 1400 : 200;
        QVERIFY(!host->confine(QRegion(QRect(otherMonitorX, 100, 100, 100))));
        QVERIFY(host->desktopConfinementEngaged()); // Rejected requests keep the current domain.

        // Native wheel events take the ordinary path with the desktop domain engaged: the wheel
        // source and notch count too, as on one monitor since a5e3c1f (2026-10-22).
        QVERIFY(driver.send("wheel v 1", "ok"));
        QCOMPARE(probe.next("scroll"), QString("scroll wheel 0.00 15.00 discrete 0 1"));
        QVERIFY(driver.send("rel 2000 0", "ok"));
        QTRY_VERIFY(observed.position && observed.position->x() > domain.right() - 20 &&
                    observed.position->x() < domain.x() + domain.width());
        QVERIFY(host->desktopConfinementEngaged());
        QVERIFY(moveInside());
        QVERIFY(!probe.next("enter").isEmpty());
        QVERIFY(probe.send("relative", "relative-ready"));

        // Games temporarily own the same host constraint. Full raw deltas survive; the
        // ordinary desktop confinement is suspended, not layered over the client lock.
        QVERIFY(probe.send("lock persistent", "requested"));
        QVERIFY(!probe.next("locked").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured() && host->engaged());
        QVERIFY(!host->desktopConfinementEngaged());
        probe.skip();
        QVERIFY(driver.send("rel 1800 -100", "ok"));
        QCOMPARE(probe.next("relative"), QString("relative 1800.00 -100.00 1800.00 -100.00"));
        pointerReleaseChord(&scene.view);
        QVERIFY(!probe.next("unlocked").isEmpty());
        QTRY_VERIFY(!manager.pointerCaptured() && host->desktopConfinementEngaged());
        QVERIFY(probe.send("drop", "dropped"));

        // A client's smaller confinement replaces desktop policy, then hands it back.
        QVERIFY(moveInside());
        QVERIFY(driver.send("button 272 1", "ok"));
        QVERIFY(driver.send("button 272 0", "ok"));
        QVERIFY(!probe.next("button 272 1").isEmpty());
        QVERIFY(probe.send("confine persistent 20 20 100 80", "requested"));
        QVERIFY2(!probe.next("confined").isEmpty(), qPrintable(probe.lines.join(" | ")));
        QTRY_VERIFY(manager.pointerCaptured() && !host->desktopConfinementEngaged());
        probe.skip();
        QVERIFY(driver.send("rel 2000 0", "ok"));
        QCOMPARE(probe.next("relative"), QString("relative 2000.00 0.00 2000.00 0.00"));
        const auto motion = probe.next("motion").split(' ');
        QVERIFY2(motion.value(1).toDouble() >= 20 && motion.value(1).toDouble() <= 120,
                 qPrintable(motion.join(' ')));
        QVERIFY(probe.send("drop", "dropped"));
        QTRY_VERIFY(!manager.pointerCaptured() && host->desktopConfinementEngaged());

        // Losing the only host pointer while a game is locked must retire the capture before
        // trying to restore desktop policy. A replacement device then restores that policy.
        QVERIFY(probe.send("lock persistent", "requested"));
        QVERIFY(!probe.next("locked").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured() && host->engaged());
        driver.process.write("quit\n");
        QVERIFY(driver.process.waitForFinished(3000));
        QTRY_VERIFY(!manager.pointerCaptured() && !host->desktopConfinementEngaged());
        QVERIFY(probe.send("drop", "dropped"));
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        QVERIFY(moveInside());
        QTRY_VERIFY(host->desktopConfinementEngaged());
        QVERIFY(!manager.pointerCaptured());

        // Leaving the experiment releases the restriction: the same real host pointer can
        // reach the other monitor again. This is not synthetic QTest mouse positioning.
        host->setDesktopRegion({});
        QTRY_VERIFY(!host->desktopConfinementEngaged());
        QVERIFY(driver.send(QString("abs %1 200 2080 760").arg(otherMonitorX), "ok"));
        QTRY_VERIFY(observed.position && qAbs(observed.position->x() - otherMonitorX) < 2);
        QVERIFY(capture(scene.view, "mirror-pointer-domain-released-" + QString::number(domain.x()) + ".png"));
        driver.process.write("quit\n");
        QVERIFY(driver.process.waitForFinished(3000));
        probe.process.write("quit\n");
        QTRY_COMPARE(probe.process.state(), QProcess::NotRunning);
    }
    void spanningDesktopKeepsNativeApplicationUsableOnSecondScreen_data()
    {
        QTest::addColumn<bool>("mirror");
        QTest::newRow("Extend")<<false;
        QTest::newRow("Mirror-fit")<<true;
    }
    void spanningDesktopKeepsNativeApplicationUsableOnSecondScreen()
    {
        QFETCH(bool,mirror);
        // This is a rendering/input experiment, NOT multi-output protocol support.
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE_WITH_TIMEOUT(scene.view.size(),QSize(2080,760),5000);
        const QVector<DisplayOutput> outputs{{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                             {"HEADLESS-2",{1120,0,960,600},2,"90"}};
        const auto layout=DisplayLayout::create(outputs,"HEADLESS-1",mirror?DisplayLayout::Mode::Mirror:DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        scene.manager->setDisplayLayout(*layout);
        std::unique_ptr<QObject> mirrorImage;
        ExperimentalMirrorInput relay;
        relay.view=&scene.view;
        relay.layout=layout;
        if(mirror) {
            // Keep the full host window; only the desktop source becomes 1120x760.
            scene.view.rootObject()->setWidth(1120);
            scene.view.rootObject()->setHeight(760);
            relay.picture=layout->mirrorPicture("HEADLESS-2");
            QQmlComponent component(scene.view.engine());
            component.setData("import QtQuick\nShaderEffectSource { live:true; recursive:false; smooth:true }",QUrl());
            mirrorImage.reset(component.create());
            QVERIFY2(mirrorImage,qPrintable(component.errorString()));
            auto *item=qobject_cast<QQuickItem *>(mirrorImage.get());
            QVERIFY(item);
            item->setParentItem(scene.view.contentItem());
            item->setPosition(relay.picture.topLeft());
            item->setSize(relay.picture.size());
            QVERIFY(item->setProperty("sourceItem",QVariant::fromValue(scene.view.rootObject())));
            scene.view.installEventFilter(&relay);
        }
        auto &manager=*scene.manager;
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"SecondScreen"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe SecondScreen").isEmpty());
        const auto id=first(manager,"Native Probe SecondScreen").value("id").toULongLong();
        const auto failureState=qScopeGuard([&]{
            if(QTest::currentTestFailed()) {
                qWarning()<<"Multi-display owned probe state"<<QJsonDocument::fromVariant(manager.snapshot()).toJson(QJsonDocument::Compact);
                capture(scene.view,"multi-display-policy-failure.png");
            }
        });
        const int windowX=mirror?150:1250;
        manager.moveWindow(id,windowX,80);
        QTRY_COMPARE(first(manager,"Native Probe SecondScreen").value("x").toInt(),windowX);
        QDBusInterface api("org.frankenstein.NativeProbeSecondScreen","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        LineProcess pointer;
        pointer.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver",{});
        QVERIFY(pointer.process.waitForStarted());
        QVERIFY(!pointer.next("driver-ready").isEmpty());
        QVERIFY(pointer.send("abs 1400 200 2080 760","ok"));
        QVERIFY(pointer.send("button 272 1","ok"));
        QVERIFY(pointer.send("button 272 0","ok"));
        QTRY_VERIFY(QDBusReply<int>(api.call("MousePresses")).value()>0);
        QVERIFY(typeAscii(&scene.view,"second monitor"));
        QTRY_COMPARE(QDBusReply<QString>(api.call("Text")).value(),QString("second monitor"));
        if(mirror) {
            // Read back actual rendered pixels, not just input state. Solid client
            // interior plus several wallpaper patches catch an empty/stale mirror.
            const auto mirroredPixelsMatch=[&]{
                const auto frame=scene.view.grabWindow();
                if(frame.isNull()) return false;
                const double dpr=frame.devicePixelRatio();
                for(const QPointF source : {QPointF(300,180),QPointF(700,450),QPointF(850,350)}) {
                    const QPointF target=relay.picture.topLeft()+QPointF(source.x()*relay.picture.width()/1120,
                                                                        source.y()*relay.picture.height()/760);
                    int error=0;
                    for(int dy=-2;dy<=2;++dy) for(int dx=-2;dx<=2;++dx) {
                        const auto a=frame.pixelColor(qRound(source.x()*dpr)+dx,qRound(source.y()*dpr)+dy);
                        const auto b=frame.pixelColor(qRound(target.x()*dpr)+dx,qRound(target.y()*dpr)+dy);
                        error+=qAbs(a.red()-b.red())+qAbs(a.green()-b.green())+qAbs(a.blue()-b.blue());
                    }
                    if(error>25*3*30) return false;
                }
                return true;
            };
            QTRY_VERIFY(mirroredPixelsMatch());
            const auto presses=QDBusReply<int>(api.call("MousePresses")).value();
            QVERIFY(pointer.send("abs 1130 200 2080 760","ok")); // Left letterbox, no phantom click.
            QVERIFY(pointer.send("button 272 1","ok"));
            QVERIFY(pointer.send("button 272 0","ok"));
            QCOMPARE(QDBusReply<int>(api.call("MousePresses")).value(),presses);
        }
        QVERIFY(capture(scene.view,mirror?"mirror-fit-second-screen.png":"spanning-second-screen.png"));
        if(!mirror) {
            manager.moveWindow(id,950,80); // Same client straddles the scale boundary.
            QTRY_COMPARE(first(manager,"Native Probe SecondScreen").value("x").toInt(),950);
            QVERIFY(capture(scene.view,"spanning-boundary.png"));
            manager.moveWindow(id,1250,80);
            QVERIFY(QDBusReply<bool>(api.call("FullScreenOn","HEADLESS-2")).value());
            QTRY_VERIFY(first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),960);
            QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),600);
            const auto framePosition=[&]{
                const auto currentId=first(manager,"Native Probe SecondScreen").value("id").toULongLong();
                auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(currentId));
                return frame?frame->position():QPointF(-1,-1);
            };
            QTRY_COMPARE(framePosition(),QPointF(1120,0));
            QVERIFY(capture(scene.view,"second-monitor-fullscreen.png"));
            api.call("SetFullScreen",false);
            QTRY_VERIFY(!first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),360);
            QTRY_COMPARE(framePosition(),QPointF(1250,80));
            const auto secondPrimary=DisplayLayout::create(outputs,"HEADLESS-2",DisplayLayout::Mode::Extend);
            QVERIFY(secondPrimary);
            // Normal position and fullscreen content size are different pieces
            // of geometry. A primary switch must keep the actual fullscreen
            // monitor even when combining those values would overlap screen two.
            manager.moveWindow(first(manager,"Native Probe SecondScreen").value("id").toULongLong(),900,80);
            QTRY_COMPARE(framePosition(),QPointF(900,80));
            // With real outputs Qt names a monitor in its fullscreen request.
            // Select screen one explicitly for this primary-switch regression.
            QVERIFY(QDBusReply<bool>(api.call("FullScreenOn","HEADLESS-1")).value());
            QTRY_VERIFY(first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),1120);
            QTRY_COMPARE(framePosition(),QPointF(0,0));
            manager.setDisplayLayout(*secondPrimary);
            QTRY_COMPARE(framePosition(),QPointF(0,0));
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),1120);
            api.call("SetFullScreen",false);
            QTRY_VERIFY(!first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),360);
            auto *bar=visualItem(scene.view.contentItem(),"desktop-menu-bar");
            auto *strip=visualItem(scene.view.contentItem(),"control-strip");
            QVERIFY(bar && strip);
            QTRY_COMPARE(bar->position(),QPointF(1120,0));
            QTRY_COMPARE(bar->width(),qreal(960));
            QTRY_VERIFY(strip->x()>=1120 && strip->x()+strip->width()<=2080);
            QVERIFY(capture(scene.view,"second-primary-desktop.png"));
            manager.moveWindow(first(manager,"Native Probe SecondScreen").value("id").toULongLong(),1250,80);
            QVERIFY(QDBusReply<bool>(api.call("FullScreenOn","HEADLESS-2")).value());
            QTRY_VERIFY(first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),960);
            // A topology replacement simulates removal at the policy boundary;
            // it does not yet prove automatic hotplug detection by the supervisor.
            manager.setDisplayLayout(DisplayLayout::single({1120,760}));
            QTRY_COMPARE(bar->position(),QPointF(0,0));
            QTRY_VERIFY(first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),1120);
            QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),760);
            QTRY_COMPARE(framePosition(),QPointF(0,0));
            api.call("SetFullScreen",false);
            QTRY_VERIFY(!first(manager,"Native Probe SecondScreen").value("fullScreen").toBool());
            QTRY_VERIFY(first(manager,"Native Probe SecondScreen").value("x").toInt()+360<=1120);
        }
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
        if(!mirror) {
            // Real desktop delegate placement over the actual short monitor:
            // y=650 lies below screen two, although inside the spanning canvas.
            manager.setDisplayLayout(*layout);
            auto *items=qobject_cast<DesktopItems *>(manager.desktopItems());
            QVERIFY(items);
            QFile document(items->directory()+"/Across Screens.txt");
            QVERIFY(document.open(QIODevice::WriteOnly));
            document.write("screen layout must not alter these bytes");document.close();
            items->refresh();
            QModelIndex entry;
            for(int row=0;row<items->rowCount();++row)
                if(items->data(items->index(row),DesktopItems::NameRole)==QString("Across Screens.txt")) entry=items->index(row);
            QVERIFY(entry.isValid());
            items->select(items->data(entry,DesktopItems::KeyRole).toString());
            const QPoint start(items->data(entry,DesktopItems::XRole).toInt(),items->data(entry,DesktopItems::YRole).toInt());
            items->beginDrag();items->moveSelected(1300-start.x(),650-start.y());
            items->finishDrag(1400,550);
            auto *icon=visualItem(scene.view.contentItem(),"desktop-entry-Across Screens.txt");
            QTRY_VERIFY((icon=visualItem(scene.view.contentItem(),"desktop-entry-Across Screens.txt")));
            QTRY_VERIFY(icon->x()>=1120 && icon->x()+icon->width()<=2080);
            QTRY_VERIFY(icon->y()>=14 && icon->y()+icon->height()<=600);
            QVERIFY(!items->acceptsPoint(1400,650));
            QVERIFY(capture(scene.view,"secondary-icon-rescue.png"));
            QVERIFY(document.open(QIODevice::ReadOnly));
            QCOMPARE(document.readAll(),QByteArray("screen layout must not alter these bytes"));
        }
        scene.view.removeEventFilter(&relay);
        mirrorImage.reset();
        qInfo()<<"Experimental spanning canvas"<<scene.view.size()<<"DPR"<<scene.view.devicePixelRatio();
    }
    // Each screen has its own workspaces, and unplugging one never hides the windows it showed
    // (Lily Hewitt, 2026-11-12: a laptop going to and from its dock).
    void eachScreenHasItsOwnWorkspaces()
    {
        const auto ipc=qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."),"Requires the owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s",ipc,QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(),0);
        QTRY_COMPARE_WITH_TIMEOUT(scene.view.size(),QSize(2080,760),5000);
        const auto both=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"},
                                               {"HEADLESS-2",{1120,0,960,600},2,"90"}},
                                              "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(both);
        auto &manager=*scene.manager;
        manager.setDisplayLayout(*both);
        QTRY_COMPARE(manager.screenWorkspaces(),(QVariantMap{{"HEADLESS-1",1},{"HEADLESS-2",1}}));
        QProcess panel,dock;
        const auto stop=qScopeGuard([&]{for(auto *p:{&panel,&dock})if(p->state()!=QProcess::NotRunning){p->kill();p->waitForFinished(3000);}});
        for(auto [process,name]:{std::pair{&panel,"Panel"},std::pair{&dock,"Dock"}}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            QVERIFY(process->waitForStarted());
            QTRY_VERIFY(!first(manager,QString("Native Probe ")+name).isEmpty());
        }
        const auto window=[&](const char *name){return first(manager,QString("Native Probe ")+name);};
        const auto dockId=window("Dock").value("id").toULongLong(), panelId=window("Panel").value("id").toULongLong();
        manager.moveWindow(panelId,100,80);
        manager.moveWindow(dockId,1250,80);
        QTRY_COMPARE(window("Dock").value("x").toInt(),1250);
        // Workspace 3 on the dock's screen, chosen while its window is in front.
        manager.activate(dockId);
        QTRY_VERIFY(window("Dock").value("active").toBool());
        manager.showWorkspace(3);
        QTRY_COMPARE(manager.screenWorkspaces(),(QVariantMap{{"HEADLESS-1",1},{"HEADLESS-2",3}}));
        QTRY_VERIFY(!window("Dock").value("visible").toBool());
        QVERIFY(window("Panel").value("visible").toBool()); // the other screen keeps its workspace
        // Going back to the dock's window shows its workspace there again.
        manager.activate(dockId);
        QTRY_COMPARE(manager.screenWorkspaces().value("HEADLESS-2").toInt(),1);
        QTRY_VERIFY(window("Dock").value("visible").toBool());
        // The panel's screen goes to workspace 4; the panel's window waits on 1.
        manager.activate(panelId);
        QTRY_VERIFY(window("Panel").value("active").toBool());
        manager.showWorkspace(4);
        QTRY_VERIFY(!window("Panel").value("visible").toBool());
        // The dock is unplugged: its window comes to the panel, on the workspace showing there.
        const auto single=DisplayLayout::create({{"HEADLESS-1",{0,0,1120,760},1.5,"normal"}},
                                                "HEADLESS-1",DisplayLayout::Mode::Extend);
        QVERIFY(single);
        manager.setDisplayLayout(*single);
        QTRY_COMPARE(manager.screenWorkspaces(),(QVariantMap{{"HEADLESS-1",4}}));
        QTRY_VERIFY(window("Dock").value("x").toInt()+window("Dock").value("width").toInt()<=1120);
        QTRY_COMPARE(window("Dock").value("workspace").toInt(),4);
        QTRY_VERIFY(window("Dock").value("visible").toBool());
        QCOMPARE(window("Panel").value("workspace").toInt(),1); // still waiting on 1
        QVERIFY(!window("Panel").value("visible").toBool());
        QVERIFY(capture(scene.view,"workspaces-undocked.png"));
    }
    void openOnDisplayRemembersTheMonitorAnApplicationOpensOn()
    {
        // Application menu ▸ Open On Display (Rocky, update 57): new windows of that application
        // open on the chosen monitor; System Default goes back to the main one.
        const auto ipc = qEnvironmentVariable("FRANKENSTEIN_HEADLESS_IPC");
        QVERIFY2(ipc.startsWith("/tmp/platinum-headless."), "Requires owned two-output venue");
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess command;
        command.start("swaymsg", {"-s", ipc, QString("[pid=%1] fullscreen enable global").arg(QCoreApplication::applicationPid())});
        QVERIFY(command.waitForFinished(3000));
        QCOMPARE(command.exitCode(), 0);
        QTRY_COMPARE(scene.view.size(), QSize(2080, 760));
        const QString left = "HEADLESS-1", right = "HEADLESS-2";
        const QRect leftRect(0, 0, 1120, 760), rightRect(1120, 0, 960, 600);
        const auto layout = DisplayLayout::create({{left, leftRect, 1.5, "normal"}, {right, rightRect, 2, "90"}},
                                                  left, DisplayLayout::Mode::Extend);
        QVERIFY(layout);
        auto &manager = *scene.manager;
        manager.setDisplayLayout(*layout);
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        const auto open = [&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
            // The killed probe's window can still be listed for a moment: found at once, it then
            // vanished before the new one mapped (flaky after eachScreenHasItsOwnWorkspaces, 2026-12-31).
            for (int attempt = 0; attempt < 200 && !first(manager, "Native Probe Placed").isEmpty(); ++attempt)
                QTest::qWait(25);
            app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Placed"});
            if (!app.waitForStarted())
                return QVariantMap{};
            QVariantMap window;
            for (int attempt = 0; attempt < 200 && window.isEmpty(); ++attempt, QTest::qWait(25))
                window = first(manager, "Native Probe Placed");
            QTest::qWait(100); // the first placement settles after the initial fit
            return first(manager, "Native Probe Placed");
        };
        auto window = open();
        QVERIFY(!window.isEmpty());
        QVERIFY(leftRect.contains(window.value("x").toInt(), window.value("y").toInt()));
        auto id = window.value("id").toULongLong();
        const auto options = manager.launchDisplayOptions(id);
        QCOMPARE(options.size(), 3);
        QCOMPARE(options.first().toMap().value("label").toString(), QString("System Default"));
        QVERIFY(options.first().toMap().value("selected").toBool());
        // The Application menu lists them, under Open On Display.
        auto *root = scene.view.rootObject();
        manager.activate(id);
        QVariant entries;
        QVERIFY(QMetaObject::invokeMethod(root, "shellMenuEntries", Q_RETURN_ARG(QVariant, entries),
                                          Q_ARG(QVariant, root->property("barEntries").toList().size())));
        const auto commands = entries.value<QJSValue>().toVariant().toList();
        const auto menu = std::find_if(commands.cbegin(), commands.cend(), [](const QVariant &entry) {
            return entry.toMap().value("text").toString() == "Open On Display"; });
        QVERIFY(menu != commands.cend());
        QCOMPARE(menu->toMap().value("children").toList().size(), 3);

        QVERIFY(manager.setLaunchDisplay(id, right));
        QVERIFY(!manager.launchDisplayOptions(id).first().toMap().value("selected").toBool());
        window = open();
        QVERIFY(!window.isEmpty());
        QVERIFY2(rightRect.contains(window.value("x").toInt(), window.value("y").toInt()),
                 qPrintable(QString("%1,%2").arg(window.value("x").toInt()).arg(window.value("y").toInt())));
        id = window.value("id").toULongLong();
        QVERIFY(manager.setLaunchDisplay(id, {}));
        window = open();
        QVERIFY(leftRect.contains(window.value("x").toInt(), window.value("y").toInt()));
    }
#endif
    void initialFullscreenIntentSurvivesTheFirstMappedBuffer()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"InitialFull","--start-fullscreen"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(first(manager,"Native Probe InitialFull").value("fullScreen").toBool());
        const auto id=first(manager,"Native Probe InitialFull").value("id").toULongLong();
        QDBusInterface api("org.frankenstein.NativeProbeInitialFull","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),scene.view.width());
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),scene.view.height());
        auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
        QVERIFY(frame);
        QTRY_COMPARE(frame->position(),QPointF(0,0));
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void browsersReceiveHostClicksAndOpenUsableChildWindows_data()
    {
        QTest::addColumn<bool>("chromium");
        QTest::addColumn<bool>("touch");
        QTest::newRow("Chromium") << true << false;
        QTest::newRow("Firefox") << false << false;
        QTest::newRow("Chromium touch") << true << true;
        QTest::newRow("Firefox touch") << false << true;
    }
    void browsersReceiveHostClicksAndOpenUsableChildWindows()
    {
        QFETCH(bool,chromium);
        QFETCH(bool,touch);
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        const auto profile=scene.files.path()+"/profile";
        const auto home=scene.files.path()+"/home";
        QVERIFY(QDir().mkpath(home));
        if(!chromium) {
            QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
            QFile preferences(profile+"/browsers/firefox/prefs.js");
            QVERIFY(preferences.open(QIODevice::WriteOnly));
            preferences.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                              "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                              "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                              "user_pref(\"extensions.enabledScopes\",1);\n"
                              "user_pref(\"extensions.autoDisableScopes\",15);\n"
                              "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n");
        }
        const QByteArray page="<!doctype html><title>Loading host clicks</title>"
            "<div style='height:2400px'></div>"
            "<a href='#clicked' style='position:absolute;left:50px;top:60px;width:150px;height:60px' "
            "onclick=\"document.title='PD Clicked link'\">Search result</a>"
            "<button style='position:absolute;left:300px;top:180px;width:180px;height:60px' "
            "onclick=\"window.open('/popup','OwnedPopup','width=420,height=280')\">Open sign-in shaped window</button>"
            "<script>let clicked=false;const ready=()=>{if(!clicked)document.title='PD Clicks '+innerWidth+' '+innerHeight};"
            "addEventListener('load',ready);addEventListener('resize',ready);"
            "document.querySelector('a').addEventListener('click',()=>clicked=true);"
            "addEventListener('scroll',()=>document.title='PD Scrolled '+scrollY)</script>";
        // "Ready" means painted (two animation frames after load or resize), so the title is not
        // set before the new window has rendered. The test also waits for the window's size to
        // settle before clicking (see below).
        const QByteArray popup="<!doctype html><title>Loading owned popup</title>"
            "<input style='position:absolute;left:50px;top:60px;width:200px;height:40px' "
            "oninput=\"document.title='PD Popup typed '+this.value\">"
            "<script>let inputFocused=false;const input=document.querySelector('input');"
            "input.addEventListener('focus',()=>{inputFocused=true;document.title='PD Popup input focused'});"
            "const ready=()=>requestAnimationFrame(()=>requestAnimationFrame(()=>{"
            "if(!inputFocused)document.title='PD Popup ready '+innerHeight}));"
            "addEventListener('load',ready);addEventListener('resize',ready)</script>";
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        connect(&server,&QTcpServer::newConnection,&server,[&] {
            while(auto *socket=server.nextPendingConnection()) {
                connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
                connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                    auto request=socket->property("request").toByteArray()+socket->readAll();
                    socket->setProperty("request",request);
                    if(!request.contains("\r\n\r\n"))return;
                    const auto body=request.startsWith("GET /popup ")?popup:page;
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: "+
                        QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                    socket->disconnectFromHost();
                });
            }
        });
        frankenstein::applications::LaunchPlan plan;
        plan.program=chromium?"/usr/bin/chromium":"/usr/lib/firefox/firefox";
        plan.arguments=chromium?QStringList{"--no-first-run","--no-default-browser-check","--new-window"}
                               :QStringList{"--new-window"};
        plan.arguments<<QString("http://127.0.0.1:%1/").arg(server.serverPort());
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QVERIFY2(prepareStyledApplication(plan,profile,error),qPrintable(error));
        auto environment=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
            QString::fromUtf8(scene.compositor.socketName()),profile,externalApplicationPlugins());
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        scene.x11.applyTo(environment);
        environment.insert("HOME",home);
        if(!chromium)environment.insert("MOZ_GTK_TITLEBAR_DECORATION","client");
        if(qEnvironmentVariableIsSet("FRANKENSTEIN_FIXTURE_PTRACER")) {
            environment.insert("LD_PRELOAD",qEnvironmentVariable("FRANKENSTEIN_FIXTURE_PTRACER"));
            environment.insert("MOZ_CRASHREPORTER_DISABLE","1");
        }
        silenceFixtureAudio(environment,scene.files.path());
        QProcess browser;
        browser.setProcessEnvironment(environment);
        browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+
            (chromium?(touch?"/chromium-touch.txt":"/chromium-host-clicks.txt"):(touch?"/firefox-touch.txt":"/firefox-host-clicks.txt")));
        const auto cleanup=qScopeGuard([&]{if(browser.state()!=QProcess::NotRunning){browser.kill();browser.waitForFinished(3000);}});
        WireTrace wire(scene.compositor);
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            capture(scene.view,chromium?(touch?"native-chromium-touch-failure.png":"native-chromium-host-clicks-failure.png"):(touch?"native-firefox-touch-failure.png":"native-firefox-host-clicks-failure.png"));
            qInfo()<<"Owned browser failure state"<<manager.snapshot();
            if(browser.state()==QProcess::Running)printThreadWaits(browser.processId());
            wire.print();}});
        browser.start(plan.program,plan.arguments);
        QVERIFY(browser.waitForStarted());
        const auto findPrefix=[&](const QString &prefix) {
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(value.toMap().value("title").toString().startsWith(prefix))return value.toMap();
            return QVariantMap{};
        };
        QVariantMap root;
        QVERIFY2(QTest::qWaitFor([&]{return !(root=findPrefix("PD Clicks ")).isEmpty();},15000),
            "The owned browser did not load the host-click fixture");
        const auto id=root.value("id").toULongLong();
        manager.moveWindow(id,120,60);
        manager.resizeWindow(id,800,500);
        QTRY_VERIFY((root=findPrefix("PD Clicks 800 ")).value("height").toInt()==500);
        auto *client=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        QVERIFY(QFileInfo(QString("/proc/%1/exe").arg(liveSurfaceClientPid(client->surface()))).canonicalFilePath()
            .endsWith(chromium?"/chromium":"/firefox"));
        LineProcess driver;
        if (!touch) {
            driver.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
            driver.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver");
            QVERIFY(!driver.next("driver-ready").isEmpty());
        }
        auto *touchscreen = touch ? QTest::createTouchDevice() : nullptr;
        const auto click=[&](QWaylandQuickItem *item,QPointF surface) {
            const auto point=item->mapToScene(item->mapFromSurface(surface));
            if (touch) {
                // No pointer hover first: Firefox's independent touch bindings
                // must both receive the gesture, not just its GPU-side binding.
                QTest::touchEvent(&scene.view, touchscreen).press(0, point.toPoint(), &scene.view);
                QTest::qWait(30);
                QTest::touchEvent(&scene.view, touchscreen).release(0, point.toPoint(), &scene.view);
                return true;
            }
            if(!driver.send(QString("abs %1 %2 %3 %4").arg(qRound(point.x())).arg(qRound(point.y()))
                .arg(scene.view.width()).arg(scene.view.height()),"ok"))return false;
            QTest::qWait(50);
            return driver.send("button 272 1","ok") && driver.send("button 272 0","ok");
        };
        const int toolbar=500-root.value("title").toString().section(' ',3,3).toInt();
        QVERIFY(toolbar>=0 && toolbar<300);
        QVERIFY(click(client,{125,qreal(toolbar+90)}));
        QTRY_VERIFY(!findPrefix("PD Clicked link").isEmpty());
        QVERIFY(click(client,{390,qreal(toolbar+210)}));
        // A new Firefox window can still be settling its size when its page reports ready: every
        // failure of this step showed a 420x323 buffer and new size limits around the ready title,
        // then 420x360, so the field's position was computed from a stale height and the click
        // landed above it. Measure only once the window's height and the page's reported inner
        // height have held for 250 ms. The deadline is unchanged.
        QVariantMap child;
        QElapsedTimer steady;
        QVERIFY2(QTest::qWaitFor([&] {
            const auto now=findPrefix("PD Popup ready ");
            if(now.isEmpty())return false;
            if(now.value("height")!=child.value("height") || now.value("title")!=child.value("title")) {
                child=now;
                steady.restart();
                return false;
            }
            return steady.elapsed()>=250;
        },8000),"The owned popup window did not settle");
        const auto childId=child.value("id").toULongLong();
        auto *childClient=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(childId)));
        QVERIFY(childClient);
        const int childToolbar=child.value("height").toInt()-child.value("title").toString().section(' ',3,3).toInt();
        QVERIFY(click(childClient,{120,qreal(childToolbar+80)}));
        QTRY_VERIFY(childClient->hasActiveFocus());
        // Shell focus is already set at mapping. Wait for the browser/content
        // process to acknowledge this actual input click before injecting a
        // whole hardware-shaped key sequence in one event-loop turn.
        QTRY_VERIFY(!findPrefix("PD Popup input focused").isEmpty());
        QVERIFY(typeAscii(&scene.view,"platinum"));
        QTRY_VERIFY(!findPrefix("PD Popup typed platinum").isEmpty());
        QVERIFY(capture(scene.view,chromium?(touch?"native-chromium-touch-popup.png":"native-chromium-host-popup.png"):(touch?"native-firefox-touch-popup.png":"native-firefox-host-popup.png")));
        manager.closeWindow(childId);
        QTRY_VERIFY(findPrefix("PD Popup").isEmpty());
        if (!touch) {
            // A mouse wheel, as the host delivers one (Lily Hewitt, 2026-10-22: "i cant scroll in chromium"):
            // three notches down over the page, 120 a notch with 15 host pixels each.
            manager.activate(id);
            QTRY_VERIFY(client->hasActiveFocus());
            const auto over = client->mapToScene(client->mapFromSurface({650, qreal(toolbar+260)}));
            for (int notch = 0; notch < 3; ++notch) {
                QWheelEvent wheel(over, scene.view.mapToGlobal(over), QPoint(0, -15), QPoint(0, -120), Qt::NoButton,
                                  Qt::NoModifier, Qt::NoScrollPhase, false, Qt::MouseEventNotSynthesized);
                QCoreApplication::sendEvent(&scene.view, &wheel);
                QTest::qWait(60);
            }
            // Firefox scrolls smoothly: its first scroll event can still be at the top.
            QTRY_VERIFY2(findPrefix("PD Scrolled ").value("title").toString().section(' ',2,2).toInt() > 0,
                         "Mouse wheel did not scroll the real browser page");
        }
        if (touch) {
            manager.activate(id);
            const auto from = client->mapToScene(client->mapFromSurface({650, qreal(toolbar+260)})).toPoint();
            const auto to = client->mapToScene(client->mapFromSurface({650, qreal(toolbar+80)})).toPoint();
            QTest::touchEvent(&scene.view, touchscreen).press(0, from, &scene.view);
            QTest::qWait(40);
            for (int step = 1; step <= 12; ++step) {
                QTest::touchEvent(&scene.view, touchscreen).move(0, from+(to-from)*step/12, &scene.view);
                QTest::qWait(20);
            }
            QTest::touchEvent(&scene.view, touchscreen).release(0, to, &scene.view);
            QTRY_VERIFY2(!findPrefix("PD Scrolled ").isEmpty(), "Finger swipe did not scroll the real browser page");
            QVERIFY(findPrefix("PD Scrolled ").value("title").toString().section(' ',2,2).toInt() > 0);
            QVERIFY(capture(scene.view, chromium ? "touch-chromium-scrolled.png" : "touch-firefox-scrolled.png"));
        }
        manager.closeWindow(id);
        QTRY_COMPARE(browser.state(),QProcess::NotRunning);
        QCOMPARE(browser.exitStatus(),QProcess::NormalExit);
        QCOMPARE(browser.exitCode(),0);
    }
    void mesaEglAndKittyCompatibilityLaunch()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        const auto evidence=qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR");
        auto environment=scene.childEnvironment();
        environment.remove("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION");
        environment.remove("DISPLAY");
        environment.remove("XAUTHORITY");
        environment.insert("HOME",scene.files.path()+"/home");
        QVERIFY(QDir().mkpath(environment.value("HOME")));
        environment.insert("WAYLAND_DEBUG","client");
        QProcess egl,terminal;
        const auto cleanup=qScopeGuard([&]{
            for(auto *process:{&egl,&terminal})if(process->state()!=QProcess::NotRunning){
                process->kill();process->waitForFinished(3000);
            }
        });
        egl.setProcessEnvironment(environment);
        egl.setStandardOutputFile(evidence+"/native-eglinfo.txt");
        egl.setStandardErrorFile(evidence+"/native-eglinfo-protocol.txt");
        egl.start("/usr/bin/eglinfo",{"-B","-p","wayland"});
        QVERIFY(egl.waitForStarted());
        QTRY_COMPARE_WITH_TIMEOUT(egl.state(),QProcess::NotRunning,15000);
        qInfo()<<"eglinfo exit"<<egl.exitCode()<<bytes(evidence+"/native-eglinfo.txt");
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        scene.x11.applyTo(environment);
        QStringList terminalArguments{"--config","NONE","--title","Platinum GPU Terminal",
            "--override","confirm_os_window_close=0",
            "/usr/bin/python3","-I","-u","-c",
            "from pathlib import Path; print('Platinum terminal ready',flush=True); "
            "Path(__import__('sys').argv[1]).write_text(input()); import time; time.sleep(60)",
            scene.files.path()+"/terminal-input.txt"};
        QString backendError;
        QVERIFY2(configureKnownApplicationBackend("/usr/bin/kitty",terminalArguments,environment,backendError),qPrintable(backendError));
        terminal.setProcessEnvironment(environment);
        terminal.setStandardOutputFile(evidence+"/native-kitty.txt");
        terminal.setStandardErrorFile(evidence+"/native-kitty-protocol.txt");
        terminal.start("/usr/bin/kitty",terminalArguments);
        QVERIFY(terminal.waitForStarted());
        QVERIFY(QTest::qWaitFor([&]{return terminal.state()==QProcess::NotRunning ||
            !first(*scene.manager,"Platinum GPU Terminal").isEmpty();},8000));
        QVERIFY2(!first(*scene.manager,"Platinum GPU Terminal").isEmpty(),
            "Compatibility terminal did not map; inspect native-kitty-protocol.txt");
        QCOMPARE(egl.exitStatus(),QProcess::NormalExit);
        QCOMPARE(egl.exitCode(),0);
        const auto id=first(*scene.manager,"Platinum GPU Terminal").value("id").toULongLong();
        auto *client=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        QTest::mouseMove(&scene.view,client->mapToScene(QPointF(80,80)).toPoint());
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},client->mapToScene(QPointF(80,80)).toPoint());
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view,"platinum"));
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Return,{},28,"\r");
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Return,{},28,"\r");
        QTRY_COMPARE(bytes(scene.files.path()+"/terminal-input.txt"),QByteArray("platinum"));
        QVERIFY(capture(scene.view,"native-kitty-egl.png"));
        scene.manager->closeWindow(first(*scene.manager,"Platinum GPU Terminal").value("id").toULongLong());
        QTRY_COMPARE(terminal.state(),QProcess::NotRunning);
        QCOMPARE(terminal.exitStatus(),QProcess::NormalExit);
        QCOMPARE(terminal.exitCode(),0);
    }
    void fullScreenAndMaximizeSurviveAWindowWithoutAMonitor()
    {
        // 2026-11-14: an X11 game through xwayland-satellite named a monitor in its full-screen
        // request while its window's view had none: with a display layout, reconcileSurfaces
        // gives a view no monitor while it is hidden or its client has bound none (binding and
        // the request arrive in one dispatch). Qt's shell item read that empty monitor and the
        // whole desktop crashed. This single-monitor scene has no layout, so empty it here.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        LineProcess probe;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath()+"/pointer-probe",{"--resizable"});
        QVERIFY(!probe.next("ready").isEmpty());
        QVariantMap window;
        QTRY_VERIFY(!(window=first(manager,"Pointer Probe")).isEmpty());
        const auto id=window.value("id").toULongLong();
        auto *client=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        for(auto *view:client->surface()->views())
            view->setOutput(nullptr);
        QTest::qWait(100);
        QVERIFY(!client->view()->output());
        probe.skip();
        QVERIFY(probe.send("fullscreen named","fullscreen-set"));
        QTRY_VERIFY(first(manager,"Pointer Probe").value("fullScreen").toBool());
        QVERIFY2(QTest::qWaitFor([&]{return !probe.pending("configure").filter(QRegularExpression(" fullscreen$")).isEmpty();}),
                 qPrintable(probe.lines.join(" | ")));
        QVERIFY(scene.view.isExposed());
        probe.skip();
        QVERIFY(probe.send("fullscreen off","fullscreen-set"));
        QTRY_VERIFY(!first(manager,"Pointer Probe").value("fullScreen").toBool());
        // Qt's maximize handler reads the same view output.
        QTest::qWait(100);
        for(auto *view:client->surface()->views())
            view->setOutput(nullptr);
        QVERIFY(!client->view()->output());
        probe.skip();
        QVERIFY(probe.send("maximize on","maximize-set"));
        QVERIFY2(!probe.next("configure").isEmpty(),qPrintable(probe.lines.join(" | ")));
        QVERIFY(!first(manager,"Pointer Probe").isEmpty());
        QVERIFY(probe.send("maximize off","maximize-set"));
        QVERIFY(!probe.next("configure").isEmpty());
    }
    void gamesLockAndConfineThePointerThroughTheHost()
    {
        // docs/relative-pointer-plan.md: real host input from the owned headless Sway through
        // wlr-virtual-pointer, so relative motion, lock and confinement are the host's own.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QVERIFY2(manager.pointerCaptureAvailable(),
                 "The headless host offers relative-pointer and pointer-constraints; the desktop must use them");
        LineProcess probe, driver;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QCOMPARE(probe.next("globals"), QString("globals relative=1 constraints=1 idle=1"));
        QVERIFY(!probe.next("ready").isEmpty());
        QVariantMap window;
        QTRY_VERIFY(!(window = first(manager, "Pointer Probe")).isEmpty());
        const auto id = window.value("id").toULongLong();
        manager.moveWindow(id, 300, 200);
        manager.activate(id);
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        // The driver talks to the host display, never the nested one.
        driver.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY2(!driver.next("driver-ready").isEmpty(), qPrintable(driver.lines.join(" | ")));
        const auto moveTo = [&](QPointF surface)
        {
            const auto scenePoint = client->mapToScene(client->mapFromSurface(surface)).toPoint();
            return driver.send(QString("abs %1 %2 %3 %4").arg(scenePoint.x()).arg(scenePoint.y())
                                   .arg(scene.view.width()).arg(scene.view.height()), "ok");
        };
        const auto relative = [&](int dx, int dy) { return driver.send(QString("rel %1 %2").arg(dx).arg(dy), "ok"); };
        const auto click = [&]
        { return driver.send("button 272 1", "ok") && driver.send("button 272 0", "ok"); };
        QVERIFY(moveTo({160, 120}));
        const auto enter = probe.next("enter");
        QVERIFY2(!enter.isEmpty(), qPrintable(probe.lines.join(" | ")));
        qInfo().noquote() << "Probe saw" << enter;
        QVERIFY(probe.send("relative", "relative-ready"));

        // Unconstrained: relative and absolute motion both arrive.
        QVERIFY(relative(7, 3));
        QCOMPARE(probe.next("relative"), QString("relative 7.00 3.00 7.00 3.00"));
        QVERIFY(!probe.next("motion").isEmpty());

        // A persistent lock: relative motion continues, absolute motion stops.
        QVERIFY(probe.send("lock persistent", "requested"));
        QVERIFY(!probe.next("locked").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured());
        probe.skip();
        QVERIFY(relative(50, -20));
        QCOMPARE(probe.next("relative"), QString("relative 50.00 -20.00 50.00 -20.00"));
        QVERIFY(relative(400, 0)); // Far past the window edge: still unclipped and still locked.
        QCOMPARE(probe.next("relative"), QString("relative 400.00 0.00 400.00 0.00"));
        QTest::qWait(150);
        QVERIFY2(probe.pending("motion").isEmpty() && probe.pending("leave").isEmpty(),
                 qPrintable(probe.lines.join(" | ")));
        // A locked game usually hides its cursor; the desktop must not keep drawing an arrow.
        QVERIFY(probe.send("cursor hide", "cursor-set"));
        QTRY_COMPARE(client->cursor().shape(), Qt::BlankCursor);
        QVERIFY(capture(scene.view, "native-pointer-locked.png"));
        QVERIFY(probe.send("cursor show", "cursor-set"));
        QTRY_COMPARE(client->cursor().shape(), Qt::BitmapCursor);
        QCOMPARE(client->cursor().hotSpot(), QPoint(3, 4));
        QCOMPARE(client->cursor().pixmap().size(), QSize(16, 16));
        QCOMPARE(client->cursor().pixmap().toImage().pixelColor(8, 8), QColor(Qt::red));

        // The release chord frees it; persistent locks wait for a new click.
        pointerReleaseChord(&scene.view);
        QVERIFY(!probe.next("unlocked").isEmpty());
        QTRY_VERIFY(!manager.pointerCaptured());
        QVERIFY(moveTo({100, 100}));
        QVERIFY(!probe.next("motion").isEmpty());
        QTest::qWait(150);
        QVERIFY(probe.pending("locked").isEmpty());
        QVERIFY(click());
        QVERIFY(!probe.next("button 272 1").isEmpty());
        QVERIFY(!probe.next("locked").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured());

        // Shell menus take the pointer back; a persistent lock returns afterwards.
        manager.beginMenu();
        QVERIFY(manager.menuOpen());
        QVERIFY(!probe.next("unlocked").isEmpty());
        QVERIFY(!manager.pointerCaptured());
        manager.endMenu();
        QVERIFY(!probe.next("locked").isEmpty());

        // A oneshot lock is defunct once deactivated.
        QVERIFY(probe.send("drop", "dropped"));
        QTRY_VERIFY(!manager.pointerCaptured());
        QVERIFY(probe.send("lock oneshot", "requested"));
        QVERIFY(!probe.next("locked").isEmpty());
        manager.beginMenu();
        QVERIFY(!probe.next("unlocked").isEmpty());
        manager.endMenu();
        QTest::qWait(200);
        QVERIFY(probe.pending("locked").isEmpty());
        QVERIFY(!manager.pointerCaptured());
        QVERIFY(probe.send("drop", "dropped"));

        // Confinement keeps the host cursor inside the region; relative motion stays unclipped.
        QVERIFY(moveTo({60, 60}));
        QVERIFY(!probe.next("motion").isEmpty());
        QVERIFY(probe.send("confine persistent 20 20 100 80", "requested"));
        QVERIFY(!probe.next("confined").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured());
        probe.skip();
        QVERIFY(relative(300, 200));
        QCOMPARE(probe.next("relative"), QString("relative 300.00 200.00 300.00 200.00"));
        QTest::qWait(150);
        const auto motions = probe.pending("motion");
        QVERIFY2(!motions.isEmpty(), qPrintable(probe.lines.join(" | ")));
        const auto last = motions.last().split(' ');
        QVERIFY2(last.value(1).toDouble() <= 120 && last.value(2).toDouble() <= 100 &&
                     last.value(1).toDouble() >= 20 && last.value(2).toDouble() >= 20,
                 qPrintable(motions.last()));
        QVERIFY(probe.pending("leave").isEmpty());
        QVERIFY(probe.send("drop", "dropped"));
        QTRY_VERIFY(!manager.pointerCaptured());

        // A second constraint on the same surface is a protocol error that ends the client,
        // and its active lock goes with it.
        QVERIFY(probe.send("lock persistent", "requested"));
        QVERIFY(!probe.next("locked").isEmpty());
        QTRY_VERIFY(manager.pointerCaptured());
        probe.process.write("duplicate\n");
        QCOMPARE(probe.next("protocol-error"), QString("protocol-error zwp_pointer_constraints_v1 1"));
        QTRY_COMPARE(probe.process.state(), QProcess::NotRunning);
        QTRY_VERIFY(!manager.pointerCaptured());
        QTRY_VERIFY(first(manager, "Pointer Probe").isEmpty());
        // The host pointer is free again: absolute motion still works (the client item is gone).
        QVERIFY(driver.send(QString("abs 40 400 %1 %2").arg(scene.view.width()).arg(scene.view.height()), "ok"));
        driver.process.write("quit\n");
        QVERIFY(driver.process.waitForFinished(3000));
    }
    void popupMenusStayOnScreen()
    {
        // Wayland applications cannot see screen positions: the compositor must flip or slide a
        // menu that would cross the screen's edge (xdg-positioner constraint adjustment). Qt
        // 6.12's compositor leaves that to us; without it, menus near an edge were cut off.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Edge"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Edge").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeEdge","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        const auto id=first(manager,"Native Probe Edge").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        QVERIFY(client);
        const auto menuRect=[&]{
            const auto popups=popupItems(client);
            return popups.size()==1 && popups.first()->surface() && popups.first()->surface()->hasContent()
                       ? popups.first()->mapRectToScene(popups.first()->boundingRect()) : QRectF();
        };
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            qWarning()<<"Popup rect"<<menuRect();capture(scene.view,"popup-edge-failure.png");}});
        LineProcess pointer;
        pointer.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        pointer.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver",{});
        QVERIFY(!pointer.next("driver-ready").isEmpty());
        const QRectF screen(0,0,scene.view.width(),scene.view.height());
        // The bottom-right corner: the menu would cross both the right and the bottom edge.
        manager.moveWindow(id,int(screen.width())-370,int(screen.height())-250);
        manager.activate(id);
        QTRY_VERIFY(first(manager,"Native Probe Edge").value("active").toBool());
        const auto window=first(manager,"Native Probe Edge");
        // A real click first: a menu needs a recent input serial, as when a user opens one.
        QVERIFY(pointer.send(QString("abs %1 %2 %3 %4").arg(window.value("x").toInt()+180).arg(window.value("y").toInt()+140)
                                 .arg(scene.view.width()).arg(scene.view.height()),"ok"));
        QVERIFY(pointer.send("button 272 1","ok") && pointer.send("button 272 0","ok"));
        QTRY_VERIFY(QDBusReply<int>(api.call("MousePresses")).value()>0);
        api.call("ShowFileMenuAt",350,220);
        QTRY_VERIFY(!menuRect().isEmpty());
        QTest::qWait(150);
        qInfo()<<"Menu at the screen's corner:"<<menuRect()<<"screen"<<screen;
        QVERIFY2(screen.contains(menuRect()),qPrintable(QString("menu %1,%2 %3x%4 crosses the screen edge")
                     .arg(menuRect().x()).arg(menuRect().y()).arg(menuRect().width()).arg(menuRect().height())));
        // The menu still works where it was moved: it opened from the click point, so its first
        // item is next to the pointer, and Escape closes it.
        QVERIFY(capture(scene.view,"popup-flipped-at-corner.png"));
        api.call("HideFileMenu");
        QTRY_VERIFY(menuRect().isEmpty());
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void menusHangingPastTheirWindowStillTakeClicks()
    {
        // Lily Hewitt, 2026-10-31: Konsole's ☰ menu hangs below its window, and a click on that part went to
        // the desktop: Konsole was deactivated, its menu closed and Configure Konsole never opened.
        // Qt Quick had cached that the frame's children lay within it before the menu existed.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Overhang"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Overhang").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeOverhang","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        const auto id=first(manager,"Native Probe Overhang").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
        QVERIFY(client && frame);
        const auto menuRect=[&]{
            const auto popups=popupItems(client);
            return popups.size()==1 && popups.first()->surface() && popups.first()->surface()->hasContent()
                       ? popups.first()->mapRectToScene(popups.first()->boundingRect()) : QRectF();
        };
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            qWarning()<<"Menu"<<menuRect()<<"frame"<<frame->mapRectToScene(frame->boundingRect());
            capture(scene.view,"menu-overhang-failure.png");}});
        LineProcess pointer;
        pointer.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        pointer.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver",{});
        QVERIFY(!pointer.next("driver-ready").isEmpty());
        // High on the screen, so the menu has room to open downwards past the window's bottom edge.
        manager.moveWindow(id,200,60);
        manager.activate(id);
        QTRY_VERIFY(first(manager,"Native Probe Overhang").value("active").toBool());
        auto window=first(manager,"Native Probe Overhang");
        // A real click first: a menu needs a recent input serial, as when a user opens one.
        QVERIFY(pointer.send(QString("abs %1 %2 %3 %4").arg(window.value("x").toInt()+120).arg(window.value("y").toInt()+100)
                                 .arg(scene.view.width()).arg(scene.view.height()),"ok"));
        QVERIFY(pointer.send("button 272 1","ok") && pointer.send("button 272 0","ok"));
        QTRY_VERIFY(QDBusReply<int>(api.call("MousePresses")).value()>0);
        window=first(manager,"Native Probe Overhang");
        api.call("ShowFileMenuAt",30,window.value("height").toInt()-2);
        QTRY_VERIFY(!menuRect().isEmpty());
        QTest::qWait(150);
        const auto menu=menuRect();
        const auto frameBottom=frame->mapRectToScene(frame->boundingRect()).bottom();
        // Its first item, Increment Probe, lies below the window's frame.
        const QPoint item(qRound(menu.center().x()),qRound(menu.top()+menu.height()/4));
        QVERIFY2(item.y()>frameBottom+2,qPrintable(QString("menu top %1, item %2, frame bottom %3")
                     .arg(menu.top()).arg(item.y()).arg(frameBottom)));
        QVERIFY(capture(scene.view,"menu-overhang-open.png"));
        const auto before=QDBusReply<int>(api.call("Counter")).value();
        QTest::mouseMove(&scene.view,item);
        QTest::qWait(150);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},item);
        QTRY_COMPARE(QDBusReply<int>(api.call("Counter")).value(),before+1);
        QVERIFY(first(manager,"Native Probe Overhang").value("active").toBool());
        QVERIFY(!manager.desktopActive());
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void touchpadScrollingAndTouchscreenReachApplications()
    {
        // Lily Hewitt's touchpad scrolls with two fingers in small fractional steps, and their panel is a
        // touchscreen. Scrolling is real host input from the owned headless Sway through
        // wlr-virtual-pointer; touches are the desktop window's own touch events.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        LineProcess probe, driver;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        // The desktop announces wl_seat 8 (PointerFrames; Qt 6.12's own is 4); this probe binds its
        // own maximum, 5: frames, sources and stops reach it.
        QCOMPARE(probe.next("seat"), QString("seat 5"));
        QVERIFY(!probe.next("ready").isEmpty());
        QVariantMap window;
        QTRY_VERIFY(!(window = first(manager, "Pointer Probe")).isEmpty());
        const auto id = window.value("id").toULongLong();
        manager.moveWindow(id, 300, 200);
        manager.activate(id);
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        driver.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY2(!driver.next("driver-ready").isEmpty(), qPrintable(driver.lines.join(" | ")));
        const auto scenePoint = client->mapToScene(client->mapFromSurface({160, 120})).toPoint();
        QVERIFY(driver.send(QString("abs %1 %2 %3 %4").arg(scenePoint.x()).arg(scenePoint.y())
                                .arg(scene.view.width()).arg(scene.view.height()), "ok"));
        QVERIFY(!probe.next("enter").isEmpty());
        // Host pixels in this client's surface units: the desktop scales client windows.
        const double ratio = (client->mapToSurface(client->mapFromScene(QPointF(0, 100))).y() -
                              client->mapToSurface(client->mapFromScene(QPointF(0, 0))).y()) / 100;
        qInfo("Surface units per host pixel: %.3f", ratio);

        // Five slow two-finger steps of 0.4 pixel. Qt alone turned each one into nothing.
        for (int i = 0; i < 5; ++i)
            QVERIFY(driver.send("finger v 0.4", "ok"));
        const auto scrolled = [&](int column)
        {
            double total = 0;
            for (const auto &line : probe.pending("scroll"))
                total += line.split(' ').value(column).toDouble();
            return total;
        };
        QTRY_VERIFY2(qAbs(scrolled(3) - 2 * ratio) < 0.03, qPrintable(probe.lines.join(" | ")));
        for (const auto &line : probe.pending("scroll"))
            QVERIFY2(line.startsWith("scroll finger 0.00 "), qPrintable(line));
        probe.skip();
        // Lifting the fingers sends a stop (kinetic scrolling may begin) and moves nothing.
        QVERIFY(driver.send("stop v", "ok"));
        QCOMPARE(probe.next("scroll"), QString("scroll finger 0.00 0.00 stop"));
        QTest::qWait(100);
        for (const auto &line : probe.pending("scroll")) // The host may end each axis separately.
            QCOMPARE(line, QString("scroll finger 0.00 0.00 stop"));
        probe.skip();
        QVERIFY(driver.send("finger h 3", "ok"));
        const auto sideways = probe.next("scroll").split(' ');
        QVERIFY2(qAbs(sideways.value(2).toDouble() - 3 * ratio) < 0.02 && sideways.value(3) == "0.00",
                 qPrintable(probe.lines.join(" | ")));
        QVERIFY(driver.send("stop h", "ok"));
        QCOMPARE(probe.next("scroll"), QString("scroll finger 0.00 0.00 stop"));
        QTest::qWait(100);
        for (const auto &line : probe.pending("scroll"))
            QCOMPARE(line, QString("scroll finger 0.00 0.00 stop"));
        probe.skip();
        // A mouse wheel moves 15 units a notch, as the host sends it, with its notch count.
        QVERIFY(driver.send("wheel v 1", "ok"));
        QCOMPARE(probe.next("scroll"), QString("scroll wheel 0.00 15.00 discrete 0 1"));
        QVERIFY(driver.send("wheel v -2", "ok"));
        QCOMPARE(probe.next("scroll"), QString("scroll wheel 0.00 -30.00 discrete 0 -2"));
        QTest::qWait(100);
        QVERIFY2(probe.pending("scroll").isEmpty(), qPrintable(probe.lines.join(" | ")));
        driver.process.write("quit\n");
        QVERIFY(driver.process.waitForFinished(3000));

        // The touchscreen: a press, a drag and a lift arrive where the surface was touched.
        auto *touchscreen = QTest::createTouchDevice();
        const auto touchAt = client->mapToScene(client->mapFromSurface({100, 80})).toPoint();
        const auto dragTo = client->mapToScene(client->mapFromSurface({140, 110})).toPoint();
        const auto near = [](const QString &line, double x, double y)
        {
            const auto parts = line.split(' ');
            return parts.size() == 4 && qAbs(parts[2].toDouble() - x) <= 1 && qAbs(parts[3].toDouble() - y) <= 1;
        };
        QVERIFY(probe.send("touch-extra", "extra-touch-ready"));
        const auto pair = [&](const QString &operation) {
            // Resource iteration order is not protocol order. Each independently
            // bound object must receive exactly one event, whichever comes first.
            const bool got = QTest::qWaitFor([&] {
                return !probe.pending(operation).isEmpty() && !probe.pending("extra-"+operation).isEmpty();
            }, 5000);
            const auto primary = probe.pending(operation), extra = probe.pending("extra-"+operation);
            QStringList result;
            if (got && primary.size()==1 && extra.size()==1) result = {primary.first(), extra.first()};
            probe.skip();
            return result;
        };
        QTest::touchEvent(&scene.view, touchscreen).press(0, touchAt, &scene.view);
        auto received = pair("touch-down");
        QVERIFY2(received.size()==2 && near(received.value(0),100,80) && near(received.value(1),100,80),
                 qPrintable(probe.lines.join(" | ")));
        QTest::touchEvent(&scene.view, touchscreen).move(0, dragTo, &scene.view);
        received = pair("touch-motion");
        QVERIFY2(received.size()==2 && near(received.value(0),140,110) && near(received.value(1),140,110),
                 qPrintable(probe.lines.join(" | ")));
        QTest::touchEvent(&scene.view, touchscreen).release(0, dragTo, &scene.view);
        QVERIFY2(pair("touch-up").size()==2,qPrintable(probe.lines.join(" | ")));
        QTest::touchEvent(&scene.view, touchscreen).press(0, touchAt, &scene.view);
        QVERIFY2(pair("touch-down").size()==2,qPrintable(probe.lines.join(" | ")));
        // Losing the Quick grab must cancel every touch binding, not leave GTK
        // holding a contact after the shell opens a menu or hides a window.
        client->setVisible(false);
        QVERIFY2(pair("touch-cancel").size()==2,qPrintable(probe.lines.join(" | ")));
        client->setVisible(true);
        QTest::touchEvent(&scene.view, touchscreen).release(0, touchAt, &scene.view);
        QVERIFY(probe.send("touch-release-extra", "extra-touch-released"));
        QTest::touchEvent(&scene.view, touchscreen).press(0, touchAt, &scene.view);
        QVERIFY(!probe.next("touch-down").isEmpty());
        QTest::touchEvent(&scene.view, touchscreen).release(0, touchAt, &scene.view);
        QVERIFY(!probe.next("touch-up").isEmpty());
        probe.process.write("quit\n");
        QVERIFY(probe.process.waitForFinished(3000));
    }
    void sdlRelativeMouseModeCapturesThePointer_data()
    {
        QTest::addColumn<QString>("driver");
        QTest::newRow("Wayland") << "wayland";
        QTest::newRow("X11") << "x11";
    }
    void sdlRelativeMouseModeCapturesThePointer()
    {
        // Games ask SDL for relative mouse mode. Over Wayland SDL locks the pointer itself; over
        // X11, Xwayland turns the game's grab into a lock or confinement through the bridge.
        QFETCH(QString, driver);
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QVERIFY(manager.pointerCaptureAvailable());
        if (driver == "x11")
        {
            QVERIFY2(!X11Bridge::helperPath().isEmpty(), "The qualified X11 bridge is part of this build");
            QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(), 10000);
        }
        auto env = scene.childEnvironment();
        env.insert("SDL_VIDEO_DRIVER", driver);
        if (driver == "x11")
            env.remove("WAYLAND_DISPLAY");
        else
            env.remove("DISPLAY");
        LineProcess game, host;
        game.process.setProcessEnvironment(env);
        game.process.start(QCoreApplication::applicationDirPath() + "/relative-mouse-probe");
        QCOMPARE(game.next("ready", 10000), "ready " + driver);
        QVariantMap window;
        QTRY_VERIFY_WITH_TIMEOUT(!(window = first(manager, "Relative Mouse Probe")).isEmpty(), 10000);
        const auto id = window.value("id").toULongLong();
        manager.moveWindow(id, 300, 200);
        manager.activate(id);
        QQuickItem *client = nullptr;
        QTRY_VERIFY((client = visualItem(scene.view.contentItem(), "client-" + QString::number(id))));
        auto *surfaceItem = qobject_cast<QWaylandQuickItem *>(client);
        QVERIFY(surfaceItem);
        QTRY_VERIFY(surfaceItem->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        host.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        host.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY(!host.next("driver-ready").isEmpty());
        const auto center = surfaceItem->mapToScene(surfaceItem->mapFromSurface(QPointF(160, 120))).toPoint();
        QVERIFY(host.send(QString("abs %1 %2 %3 %4").arg(center.x()).arg(center.y())
                              .arg(scene.view.width()).arg(scene.view.height()), "ok"));
        QVERIFY2(!game.next("motion").isEmpty(), qPrintable(game.lines.join(" | ")));
        QVERIFY(game.send("relative 1", "relative-mode 1"));
        QTRY_VERIFY_WITH_TIMEOUT(manager.pointerCaptured(), 5000);
        game.skip();
        const auto moved = [&](double wantX, double wantY)
        {
            double x = 0, y = 0;
            const bool reached = QTest::qWaitFor([&] {
                x = y = 0;
                for (const auto &line : game.pending("motion"))
                {
                    const auto parts = line.split(' ');
                    x += parts.value(3).toDouble();
                    y += parts.value(4).toDouble();
                }
                return qAbs(x - wantX) < 1 && qAbs(y - wantY) < 1;
            }, 3000);
            if (!reached)
                qInfo() << "Relative motion seen" << x << y << game.pending("motion");
            return reached;
        };
        QVERIFY(host.send("rel 40 10", "ok"));
        QVERIFY(host.send("rel 300 -60", "ok")); // Beyond the window: games keep turning.
        QVERIFY(moved(340, -50));
        QVERIFY(manager.pointerCaptured());
        QVERIFY(capture(scene.view, "native-sdl-relative-" + driver + ".png"));
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        QVERIFY(keyboard.send("chord ctrl+alt+escape", "ok"));
        QTRY_VERIFY(!manager.pointerCaptured());
        QVERIFY(game.send("relative 0", "relative-mode 0"));
        game.process.write("quit\n");
        QTRY_COMPARE_WITH_TIMEOUT(game.process.state(), QProcess::NotRunning, 5000);
        host.process.write("quit\n");
        QVERIFY(host.process.waitForFinished(3000));
    }
    void notificationsAppearAsPlatinumAlerts()
    {
        // docs/tray-and-notifications.md: libnotify's own client against the desktop's server.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *server = manager.notifications();
        QVERIFY(server);
        auto bus = QDBusConnection::sessionBus();
        QCOMPARE(bus.interface()->serviceOwner("org.freedesktop.Notifications").value(), bus.baseService());
        NotificationSignals signals_;
        QVERIFY(bus.connect("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                            "org.freedesktop.Notifications", "NotificationClosed", &signals_,
                            SLOT(notificationClosed(uint,uint))));
        QVERIFY(bus.connect("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                            "org.freedesktop.Notifications", "ActionInvoked", &signals_,
                            SLOT(actionInvoked(uint,QString))));
        QVERIFY(bus.connect("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                            "org.freedesktop.Notifications", "ActivationToken", &signals_,
                            SLOT(activationToken(uint,QString))));
        QDBusInterface api("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                           "org.freedesktop.Notifications");
        const QDBusReply<QStringList> capabilities = api.call("GetCapabilities");
        QVERIFY(capabilities.isValid() && capabilities.value().contains("actions"));
        QVERIFY(!capabilities.value().contains("body-markup"));
        const auto alerts = [&] { return server->property("alerts").toList(); };
        const auto send = [&](const QStringList &arguments, QString *output = nullptr) {
            QProcess notify;
            notify.setProcessEnvironment(scene.childEnvironment());
            notify.start("/usr/bin/notify-send", arguments);
            // The server lives in this process: keep the event loop running while waiting.
            const bool done = QTest::qWaitFor([&] { return notify.state() == QProcess::NotRunning; }, 5000) &&
                              notify.exitStatus() == QProcess::NormalExit && notify.exitCode() == 0;
            if (output)
                *output = QString::fromUtf8(notify.readAllStandardOutput()).trimmed();
            return done;
        };
        const auto clickItem = [&](const QString &name) {
            if (scene.view.grabWindow().isNull())
                return false;
            auto *item = visualItem(scene.view.contentItem(), name);
            if (!item || !item->isVisible())
                return false;
            item->parentItem()->ensurePolished();
            QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                              item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
            return true;
        };

        QString printed;
        QVERIFY(send({"-a", "Probe Mail", "-i", "dialog-information", "-p", "New message",
                      "From the qualification fixture"}, &printed));
        const auto id = printed.toUInt();
        QVERIFY(id > 0);
        QTRY_COMPARE(alerts().size(), 1);
        auto alert = alerts().first().toMap();
        QCOMPARE(alert.value("id").toUInt(), id);
        QCOMPARE(alert.value("application").toString(), QString("Probe Mail"));
        QCOMPARE(alert.value("summary").toString(), QString("New message"));
        QCOMPARE(alert.value("body").toString(), QString("From the qualification fixture"));
        QVERIFY2(alert.value("icon").toString().startsWith("image://platinum/notification/"),
                 qPrintable(alert.value("icon").toString()));
        QQuickItem *frame = nullptr;
        QTRY_VERIFY((frame = visualItem(scene.view.contentItem(), "notification-" + QString::number(id))) &&
                    frame->isVisible());
        const auto corner = frame->mapToScene(QPointF(frame->width(), 0));
        QCOMPARE(qRound(corner.x()), scene.view.width() - 8);
        QVERIFY(corner.y() >= 26);
        QVERIFY(capture(scene.view, "native-notification.png"));

        // Replacing keeps the id and the alert's place.
        QVERIFY(send({"-r", QString::number(id), "-p", "Updated message"}, &printed));
        QCOMPARE(printed.toUInt(), id);
        QTRY_COMPARE(alerts().first().toMap().value("summary").toString(), QString("Updated message"));
        QCOMPARE(alerts().size(), 1);

        // The close box dismisses (reason 2).
        QVERIFY(clickItem("notification-close-" + QString::number(id)));
        QTRY_VERIFY(alerts().isEmpty());
        QTRY_VERIFY(signals_.closed.contains(qMakePair(id, 2u)));

        // An expiry time closes it on its own (reason 1).
        QVERIFY(send({"-t", "300", "-p", "Brief"}, &printed));
        const auto brief = printed.toUInt();
        QTRY_COMPARE(alerts().size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(alerts().isEmpty(), 3000);
        QTRY_VERIFY(signals_.closed.contains(qMakePair(brief, 1u)));

        // Actions are buttons; the sender learns which one was chosen.
        QProcess question;
        question.setProcessEnvironment(scene.childEnvironment());
        question.start("/usr/bin/notify-send", {"-A", "reply=Reply", "-A", "later=Later", "Question"});
        QTRY_COMPARE(alerts().size(), 1);
        const auto asked = alerts().first().toMap().value("id").toUInt();
        QCOMPARE(alerts().first().toMap().value("actions").toList().size(), 2);
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "notification-action-later"));
        QVERIFY(capture(scene.view, "native-notification-actions.png"));
        // (QTRY re-evaluates its expression after success, so never wrap a click in it.)
        QVERIFY(clickItem("notification-action-reply"));
        QTRY_COMPARE_WITH_TIMEOUT(question.state(), QProcess::NotRunning, 5000);
        QCOMPARE(QString::fromUtf8(question.readAllStandardOutput()).trimmed(), QString("reply"));
        QVERIFY(signals_.actions.contains(qMakePair(asked, QString("reply"))));
        // Before it, a token lets the application come forward (spec 1.2, xdg-activation).
        QCOMPARE(signals_.order, QStringList({"token", "action"}));
        QCOMPARE(signals_.tokens.size(), 1);
        QCOMPARE(signals_.tokens.first().first, asked);
        QVERIFY(signals_.tokens.first().second.size() >= 32);
        QTRY_VERIFY(alerts().isEmpty());

        // A click on the alert itself is the default action.
        QProcess open;
        open.setProcessEnvironment(scene.childEnvironment());
        open.start("/usr/bin/notify-send", {"-A", "default=Open", "Click me"});
        QTRY_COMPARE(alerts().size(), 1);
        const auto clicked = alerts().first().toMap().value("id").toUInt();
        QVERIFY(alerts().first().toMap().value("actions").toList().isEmpty());
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "notification-body-" + QString::number(clicked)));
        QVERIFY(clickItem("notification-body-" + QString::number(clicked)));
        QTRY_COMPARE_WITH_TIMEOUT(open.state(), QProcess::NotRunning, 5000);
        QCOMPARE(QString::fromUtf8(open.readAllStandardOutput()).trimmed(), QString("default"));

        // The sender may close it (reason 3); at most four alerts are kept.
        for (int i = 0; i < 5; ++i)
            QVERIFY(send({"-p", QString("Alert %1").arg(i)}, &printed));
        QTRY_COMPARE(alerts().size(), 4);
        QCOMPARE(alerts().first().toMap().value("summary").toString(), QString("Alert 1"));
        const auto last = printed.toUInt();
        QVERIFY(api.call("CloseNotification", last).type() == QDBusMessage::ReplyMessage);
        QTRY_VERIFY(signals_.closed.contains(qMakePair(last, 3u)));
        QCOMPARE(alerts().size(), 3);
    }
    void trayItemsBecomeControlStripModules()
    {
        // A libappindicator3 tray application, as Steam and blueman are, on the session bus.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *items = manager.statusItems();
        QVERIFY(items);
        auto env = scene.childEnvironment();
        env.insert("GDK_BACKEND", "wayland");
        // As launched applications get (launch_environment.cpp): the private bus has no dconf,
        // which would otherwise leave a lock directory in the session runtime.
        env.insert("GSETTINGS_BACKEND", "keyfile");
        LineProcess tray;
        tray.process.setProcessEnvironment(env);
        tray.process.start("/usr/bin/python3",
                           {"-I", QFINDTESTDATA("status_item_probe.py")});
        QVERIFY2(!tray.next("ready", 10000).isEmpty(), qPrintable(tray.lines.join(" | ")));
        const auto entry = [&] {
            for (const auto &value : items->property("items").toList())
                if (value.toMap().value("id") == "platinum-status-probe")
                    return value.toMap();
            return QVariantMap{};
        };
        QTRY_VERIFY_WITH_TIMEOUT(!entry().isEmpty(), 10000);
        QCOMPARE(entry().value("title").toString(), QString("Status Probe"));
        QTRY_VERIFY(entry().value("icon").toString().startsWith("image://platinum/status/"));
        QTRY_VERIFY(entry().value("hasMenu").toBool());
        QQuickItem *module = nullptr;
        QTRY_VERIFY((module = visualItem(scene.view.contentItem(), "control-strip-status-platinum-status-probe")) &&
                    module->isVisible());
        const auto clickItem = [&](const QString &name) {
            for (int attempt = 0; attempt < 100; ++attempt)
            {
                if (!scene.view.grabWindow().isNull())
                    if (auto *item = visualItem(scene.view.contentItem(), name); item && item->isVisible())
                    {
                        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                                          item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
                        return true;
                    }
                QTest::qWait(20);
            }
            return false;
        };
        QVERIFY(clickItem("control-strip-status-platinum-status-probe"));
        auto *menu = visualItem(scene.view.contentItem(), "control-strip-menu");
        QTRY_VERIFY(menu && menu->isVisible());
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "desktop-command-status-item-Show Library"));
        QVERIFY(visualItem(scene.view.contentItem(), "desktop-command-status-open"));
        auto *toggle = visualItem(scene.view.contentItem(), "desktop-command-status-item-Do Not Disturb");
        QVERIFY(toggle && toggle->property("modelData").toMap().value("checked").toBool());
        auto *disabled = visualItem(scene.view.contentItem(), "desktop-command-status-item-Unavailable Item");
        QVERIFY(disabled && disabled->property("modelData").toMap().value("enabled") == false);
        QVERIFY(capture(scene.view, "native-tray-menu.png"));
        QVERIFY(clickItem("desktop-command-status-item-Show Library"));
        QCOMPARE(tray.next("clicked"), QString("clicked Show Library"));
        QTRY_VERIFY(!menu->isVisible());
        // A tooltip that keeps changing (qBittorrent's download speed) changes nothing shown: the
        // strip's modules stay as they are instead of being made again, which flickered their icons.
        const QPointer<QQuickItem> kept(module);
        QPointer<QQuickItem> builtIn(visualItem(scene.view.contentItem(), "control-strip-sound"));
        QVERIFY(builtIn);
        const auto unchangedIcon = entry().value("icon").toString();
        QSignalSpy changes(items, SIGNAL(itemsChanged()));
        for (int i = 0; i < 4; ++i) {
            QVERIFY(tray.send("tooltip", "tooltip sent"));
            QTest::qWait(400);
        }
        QTest::qWait(800);
        QCOMPARE(changes.count(), 0);
        QCOMPARE(entry().value("icon").toString(), unchangedIcon);
        QVERIFY(kept && builtIn);
        // Status changes follow: attention swaps the icon; passive hides the module.
        const auto icon = entry().value("icon").toString();
        QVERIFY(tray.send("attention", "status attention"));
        QTRY_COMPARE(entry().value("status").toString(), QString("NeedsAttention"));
        QTRY_VERIFY(entry().value("icon").toString() != icon);
        QVERIFY(tray.send("passive", "status passive"));
        QTRY_VERIFY(entry().isEmpty());
        QTRY_VERIFY(!visualItem(scene.view.contentItem(), "control-strip-status-platinum-status-probe"));
        QVERIFY(tray.send("active", "status active"));
        QTRY_VERIFY(!entry().isEmpty());
        // Quitting from its own menu removes the module.
        QVERIFY(clickItem("control-strip-status-platinum-status-probe"));
        QVERIFY(clickItem("desktop-command-status-item-Quit Probe"));
        QCOMPARE(tray.next("clicked"), QString("clicked Quit Probe"));
        QTRY_COMPARE_WITH_TIMEOUT(tray.process.state(), QProcess::NotRunning, 5000);
        QTRY_VERIFY(entry().isEmpty());
        QTRY_VERIFY(!visualItem(scene.view.contentItem(), "control-strip-status-platinum-status-probe"));
        QVERIFY(!menu->isVisible());
    }
    void clicksOnAHungApplicationsMenusNeverExhaustTheBus()
    {
        // A tray item and application menu that never answer a click, as a hung application's.
        // Clicks expect no reply: a call awaiting one holds a slot on the bus until the
        // application quits, and on 2026-10-21 the live desktop ran out of them ("maximum number
        // of pending replies ... has been reached"), so its later calls failed.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *items = manager.statusItems();
        auto *broker = qobject_cast<MenuBroker *>(manager.menuBroker());
        QVERIFY(items && broker);
        LineProcess silent;
        silent.process.setProcessEnvironment(scene.childEnvironment());
        silent.process.start("/usr/bin/python3", {"-I", QFINDTESTDATA("silent_menu_probe.py")});
        const auto ready = silent.next("ready", 10000).split(' ');
        QVERIFY2(ready.size() == 3, qPrintable(silent.lines.join(" | ")));
        const auto key = [&] {
            for (const auto &value : items->property("items").toList())
                if (value.toMap().value("id") == "platinum-silent-probe" && value.toMap().value("hasMenu").toBool())
                    return value.toMap().value("key").toString();
            return QString();
        };
        QTRY_VERIFY_WITH_TIMEOUT(!key().isEmpty(), 10000);
        // The desktop selects the focused window's menus again whenever its state changes (with
        // nothing focused: none), so a late event can replace this selection, as in gate 25's
        // sanitized run. Select again until the menus load; an unchanged selection is a no-op.
        const auto selectProbe = [&] { broker->select(1, ready.at(1), "/MenuBar", ready.at(2).toLongLong()); };
        QTRY_VERIFY_WITH_TIMEOUT((selectProbe(), !broker->menus().isEmpty()), 5000);
        // Well past dbus-daemon's built-in 128 pending replies per connection.
        constexpr int clicks = 200;
        for (int i = 0; i < clicks; ++i)
        {
            QVERIFY(QMetaObject::invokeMethod(items, "invoke", Q_ARG(QString, key()), Q_ARG(int, 2)));
            QVERIFY(QMetaObject::invokeMethod(items, "activate", Q_ARG(QString, key())));
            broker->invoke(2, broker->generation(), broker->revision());
        }
        const auto report = [&] {
            silent.process.write("report\n");
            return silent.next("report");
        };
        // Every click arrived, and none awaits an answer.
        const auto expected = QString("report %1 %1 %2 %2").arg(2 * clicks).arg(clicks);
        QString counts;
        (void)QTest::qWaitFor([&] { return (counts = report()) == expected; }, 10000);
        QCOMPARE(counts, expected);
        // The desktop's own calls still work.
        const auto layout = QDBusConnection::sessionBus().call(
            QDBusMessage::createMethodCall(ready.at(1), "/Menu", "com.canonical.dbusmenu", "GetLayout")
                << 0 << -1 << QStringList{},
            QDBus::Block, 3000);
        QVERIFY2(layout.type() == QDBusMessage::ReplyMessage, qPrintable(layout.errorMessage()));
    }
    void idleInhibitorsKeepTheHostAwake()
    {
        // Video and games keep the session from locking: Wayland inhibitors and the session-bus
        // ScreenSaver API both become one inhibitor at the host. Sway's own tree is the witness.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QVERIFY(manager.idleInhibitAvailable());
        const auto host = QFileInfo(qEnvironmentVariable("WAYLAND_DISPLAY")).absoluteDir();
        const auto sockets = host.entryList({"sway-ipc.*.sock"}, QDir::System);
        QCOMPARE(sockets.size(), 1);
        const auto hostInhibits = [&] {
            QProcess tree;
            tree.start("swaymsg", {"-s", host.filePath(sockets.first()), "-t", "get_tree", "-r"});
            if (!tree.waitForFinished(3000))
                return false;
            std::function<bool(const QJsonObject &)> find = [&](const QJsonObject &node) {
                if (node.value("pid").toInteger() == QCoreApplication::applicationPid())
                    return node.value("inhibit_idle").toBool();
                for (const auto *key : {"nodes", "floating_nodes"})
                    for (const auto &child : node.value(key).toArray())
                        if (find(child.toObject()))
                            return true;
                return false;
            };
            return find(QJsonDocument::fromJson(tree.readAllStandardOutput()).object());
        };
        QVERIFY(!manager.idleInhibited());
        QVERIFY(!hostInhibits());
        LineProcess probe;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QCOMPARE(probe.next("globals"), QString("globals relative=1 constraints=1 idle=1"));
        QVERIFY(!probe.next("ready").isEmpty());
        QVariantMap window;
        QTRY_VERIFY(!(window = first(manager, "Pointer Probe")).isEmpty());
        QVERIFY(probe.send("idle on", "idle-set"));
        QTRY_VERIFY(manager.idleInhibited());
        QTRY_VERIFY(hostInhibits());
        // Only a visible surface inhibits: hiding the application lifts it, showing restores it.
        manager.activate(window.value("id").toULongLong());
        QTRY_COMPARE(manager.activeApplication(), QString("PointerProbe"));
        manager.hideApplication();
        QTRY_VERIFY_WITH_TIMEOUT(!manager.idleInhibited(), 3000);
        QTRY_VERIFY(!hostInhibits());
        manager.showAllApplications();
        QTRY_VERIFY_WITH_TIMEOUT(manager.idleInhibited(), 3000);
        QVERIFY(probe.send("idle off", "idle-set"));
        QTRY_VERIFY(!manager.idleInhibited());
        QTRY_VERIFY(!hostInhibits());
        // The persistent user option is an independent request. Turning it off
        // must not cancel a video's request; ending the video must not cancel it.
        auto *appearance = qobject_cast<AppearanceSettings *>(manager.appearance());
        QVERIFY(appearance);
        QVERIFY(appearance->setKeepScreenAwake(true));
        QTRY_VERIFY(manager.idleInhibited());
        QTRY_VERIFY(hostInhibits());
        QVERIFY(probe.send("idle on", "idle-set"));
        QVERIFY(appearance->setKeepScreenAwake(false));
        QTRY_VERIFY(manager.idleInhibited());
        QTRY_VERIFY(hostInhibits());
        QVERIFY(appearance->setKeepScreenAwake(true));
        QVERIFY(probe.send("idle off", "idle-set"));
        QTRY_VERIFY(manager.idleInhibited());
        QTRY_VERIFY(hostInhibits());
        QVERIFY(appearance->setKeepScreenAwake(false));
        QTRY_VERIFY(!manager.idleInhibited());
        QTRY_VERIFY(!hostInhibits());
        // A client that disconnects while inhibiting releases it.
        QVERIFY(probe.send("idle on", "idle-set"));
        QTRY_VERIFY(manager.idleInhibited());
        probe.process.kill();
        QTRY_VERIFY(!manager.idleInhibited());
        // The session-bus API, as Chromium, SDL on X11 and Steam use it.
        QDBusInterface saver("org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                             "org.freedesktop.ScreenSaver");
        const QDBusReply<uint> cookie = saver.call("Inhibit", "Qualification", "Playing a video");
        QVERIFY(cookie.isValid() && cookie.value() > 0);
        QTRY_VERIFY(manager.idleInhibited());
        QTRY_VERIFY(hostInhibits());
        QVERIFY(saver.call("UnInhibit", cookie.value()).type() == QDBusMessage::ReplyMessage);
        QTRY_VERIFY(!manager.idleInhibited());
        // A caller that leaves the bus without UnInhibit is forgotten.
        {
            auto other = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "idle-client");
            // Asynchronous: the server answers on this thread, so a blocking call here would wait forever.
            auto request = QDBusMessage::createMethodCall("org.freedesktop.ScreenSaver", "/ScreenSaver",
                                                          "org.freedesktop.ScreenSaver", "Inhibit");
            request << QString("Qualification") << QString("Game");
            QDBusPendingReply<uint> held = other.asyncCall(request);
            QTRY_VERIFY(held.isFinished());
            QVERIFY(held.isValid() && held.value() > 0);
            // Another caller cannot end it.
            saver.call("UnInhibit", held.value());
            QTRY_VERIFY(manager.idleInhibited());
        }
        QDBusConnection::disconnectFromBus("idle-client");
        QTRY_VERIFY(!manager.idleInhibited());
        QTRY_VERIFY(!hostInhibits());
    }
    void clientsSeeTheLogicalDesktopSize()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        // Clients are presented one surface unit per desktop unit; the mode and
        // xdg-output logical size both say so, never the host's window pixels.
        const auto pixels=[&]{return scene.view.size();};
        QTRY_COMPARE(scene.compositor.defaultOutput()->currentMode().size(),pixels());
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        probe.setStandardErrorFile(QProcess::nullDevice());
        const auto cleanup=qScopeGuard([&]{
            if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}
        });
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Geometry"});
        QVERIFY(probe.waitForStarted());
        QDBusInterface api("org.frankenstein.NativeProbeGeometry","/Probe","org.frankenstein.NativeProbe");
        const auto screen=[&]{
            const QDBusReply<int> width=api.call("ScreenWidth"), height=api.call("ScreenHeight");
            return width.isValid() && height.isValid() ? QSize(width.value(),height.value()) : QSize();
        };
        QTRY_VERIFY_WITH_TIMEOUT(api.isValid() && screen().isValid(),8000);
        qInfo()<<"Desktop"<<scene.view.size()<<"ratio"<<scene.view.devicePixelRatio()
               <<"mode"<<scene.compositor.defaultOutput()->currentMode().size()<<"client screen"<<screen();
        QTRY_COMPARE(screen(),scene.view.size());
        QCOMPARE(scene.compositor.defaultOutput()->currentMode().size(),pixels());
        // A nested desktop window can be resized by its host; clients follow.
        scene.view.resize(1000,700);
        QTRY_COMPARE(scene.view.size(),QSize(1000,700));
        QTRY_COMPARE(scene.compositor.defaultOutput()->currentMode().size(),pixels());
        QTRY_COMPARE(screen(),QSize(1000,700));
        QCOMPARE(scene.compositor.defaultOutput()->currentMode().size(),pixels());
        api.call("Finish");
        QTRY_COMPARE_WITH_TIMEOUT(probe.state(),QProcess::NotRunning,5000);
    }
    void inactiveChromeAndApplicationHidingFollowMacOS9()
    {
        // docs/historical-fidelity-review.md F02/F03: an inactive window loses its
        // pinstripes and title-bar boxes; Hide Others and Show All keep the active app.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess probeA, probeB;
        const auto cleanup=qScopeGuard([&]{
            for(auto *process:{&probeA,&probeB})
                if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(3000);}
        });
        for(auto *process:{&probeA,&probeB}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath()+"/native-probe",
                           {process==&probeA ? "ChromeA" : "ChromeB"});
            QVERIFY(process->waitForStarted());
        }
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe ChromeA").isEmpty() &&
                                 !first(manager,"Native Probe ChromeB").isEmpty(),10000);
        const auto a=first(manager,"Native Probe ChromeA").value("id").toULongLong();
        const auto b=first(manager,"Native Probe ChromeB").value("id").toULongLong();
        const auto shown=[&](const char *kind,qulonglong id) {
            auto *item=visualItem(scene.view.contentItem(),QString(kind)+QString::number(id));
            return item && item->isVisible();
        };
        manager.activate(a);
        QTRY_VERIFY(first(manager,"Native Probe ChromeA").value("active").toBool());
        for(const auto *kind:{"close-box-","zoom-box-","shade-box-"}) {
            QVERIFY2(shown(kind,a),kind);
            QVERIFY2(!shown(kind,b),kind);
        }
        QVERIFY(capture(scene.view,"native-inactive-chrome.png"));
        const auto active=manager.activeApplication();
        manager.hideOtherApplications();
        QTRY_VERIFY(!first(manager,"Native Probe ChromeB").value("visible").toBool());
        QVERIFY(first(manager,"Native Probe ChromeA").value("visible").toBool());
        QCOMPARE(manager.activeApplication(),active);
        manager.showAllApplications();
        QTRY_VERIFY(first(manager,"Native Probe ChromeB").value("visible").toBool());
        QCOMPARE(manager.activeApplication(),active);
        QVERIFY(first(manager,"Native Probe ChromeA").value("active").toBool());
        manager.activate(b);
        QTRY_VERIFY(shown("close-box-",b) && !shown("close-box-",a));
        for(const auto &label:{QString("ChromeA"),QString("ChromeB")})
            QDBusInterface("org.frankenstein.NativeProbe"+label,"/Probe","org.frankenstein.NativeProbe").call("Finish");
        QTRY_COMPARE(probeA.state(),QProcess::NotRunning);
        QTRY_COMPARE(probeB.state(),QProcess::NotRunning);
    }
    void clientFullScreenCoversTheDesktopAndRestores()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        probe.setStandardErrorFile(QProcess::nullDevice());
        const auto cleanup=qScopeGuard([&]{
            if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}
        });
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) capture(scene.view,"native-fullscreen-failure.png");
        });
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"FullScreen"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe FullScreen").isEmpty(),8000);
        const auto id=first(manager,"Native Probe FullScreen").value("id").toULongLong();
        QDBusInterface api("org.frankenstein.NativeProbeFullScreen","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
        QVERIFY(client && frame);
        auto *xdg=qobject_cast<QWaylandXdgSurface *>(client->shellSurface());
        QVERIFY(xdg && xdg->toplevel());
        manager.moveWindow(id,150,90);
        QTRY_COMPARE(frame->position(),QPointF(150,90));
        const auto normal=xdg->windowGeometry().size();
        const auto origin=client->mapToScene(QPointF(0,0));
        QVERIFY(origin.y()>=20+23); // Below the menu bar and inside the title bar chrome.
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-fullscreen-before.png"));
        const auto isFull=[&]{const QDBusReply<bool> r=api.call("IsFullScreen");return r.isValid() && r.value();};
        // The client asks for full screen; the desktop grants the whole desktop.
        api.call("SetFullScreen",true);
        QTRY_VERIFY(xdg->toplevel()->fullscreen());
        QTRY_VERIFY(isFull());
        QTRY_COMPARE(xdg->windowGeometry().size(),scene.view.size());
        QTRY_COMPARE(client->mapToScene(QPointF(0,0)),QPointF(0,0));
        QVERIFY(frame->z()>visualItem(scene.view.contentItem(),"desktop-menu-bar")->z());
        QVERIFY(xdg->toplevel()->activated());
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-fullscreen.png"));
        // Leaving full screen returns the window, its size and its chrome.
        api.call("SetFullScreen",false);
        QTRY_VERIFY(!xdg->toplevel()->fullscreen());
        QTRY_VERIFY(!isFull());
        QTRY_COMPARE(xdg->windowGeometry().size(),normal);
        QTRY_COMPARE(client->mapToScene(QPointF(0,0)),origin);
        QVERIFY(xdg->toplevel()->activated());
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-fullscreen-restored.png"));
        api.call("Finish");
        QTRY_COMPARE_WITH_TIMEOUT(probe.state(),QProcess::NotRunning,5000);
    }
    void x11WindowsComeForwardWhenTheirApplicationAsks()
    {
        // Lily Hewitt's laptop, 2026-11-13/14: each time Steam started (and before Noita launched) the
        // bridge logged "No last focused toplevel, cannot focus window" and the window stayed where it
        // was. Steam's web views, Java and Qt take focus with WM_TAKE_FOCUS, and the bridge remembered
        // the focused X11 window only for windows without it. An X11 window asking to come forward
        // while an X11 window has the keyboard must come forward.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QVERIFY2(QTest::qWaitFor([&]{ return scene.x11.ready() || scene.x11.state()=="failed"; },12000),
                 "Private X11 startup timed out");
        QCOMPARE(scene.x11.state(),QString("ready"));
        auto &manager=*scene.manager;
        QVERIFY(QDir().mkpath(scene.files.path()+"/applications"));
        for(const auto *name:{"X11A","X11B"}) {
            QFile entry(scene.files.path()+"/applications/"+QString(name).toLower()+".desktop");
            QVERIFY(entry.open(QIODevice::WriteOnly));
            entry.write("[Desktop Entry]\nType=Application\nName="+QByteArray(name)+"\nExec=/usr/bin/env QT_QPA_PLATFORM=xcb "+
                ("\""+QCoreApplication::applicationDirPath()+"/native-probe\" "+name).toUtf8()+"\n");
        }
        auto *catalog=qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QTRY_VERIFY(catalog->ready());
        const auto cleanup=qScopeGuard([&]{
            for(const auto *name:{"X11A","X11B"}) {
                QDBusInterface api(QString("org.frankenstein.NativeProbe")+name,"/Probe","org.frankenstein.NativeProbe");
                if(api.isValid()) api.call("Finish");
            }
        });
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) capture(scene.view,"native-x11-activation-failure.png");
        });
        manager.launchApplication("x11a.desktop");
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11A").isEmpty(),10000);
        manager.launchApplication("x11b.desktop");
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11B").isEmpty(),10000);
        const auto idA=first(manager,"Native Probe X11A").value("id").toULongLong();
        const auto idB=first(manager,"Native Probe X11B").value("id").toULongLong();
        manager.moveWindow(idA,100,90);
        manager.moveWindow(idB,420,180);
        auto *clientA=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(idA)));
        auto *clientB=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(idB)));
        QVERIFY(clientA && clientB);
        QDBusInterface a("org.frankenstein.NativeProbeX11A","/Probe","org.frankenstein.NativeProbe");
        QDBusInterface b("org.frankenstein.NativeProbeX11B","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(a.isValid() && b.isValid());
        // B in front with the keyboard, given by a click as a person would.
        manager.activate(idB);
        QTRY_VERIFY(clientB->hasActiveFocus());
        const auto point=clientB->mapToScene(clientB->mapFromSurface(QPointF(120,120))).toPoint();
        QTest::mouseMove(&scene.view,point);
        QTest::qWait(60);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
        QTRY_VERIFY(QDBusReply<int>(b.call("MousePresses")).value()>0);
        QTRY_VERIFY(QJsonDocument::fromJson(QDBusReply<QString>(b.call("InputState")).value().toUtf8()).object()
                        .value("activeWindow").toBool());
        // A asks to come forward with _NET_ACTIVE_WINDOW alone, as Steam's web views and xdotool do
        // (Qt's own activateWindow also moves the X focus itself, which hid the problem).
        const auto activate=[&](const QString &title) {
            QProcess sender;
            auto environment=scene.childEnvironment();
            scene.x11.applyTo(environment);
            sender.setProcessEnvironment(environment);
            sender.start(QCoreApplication::applicationDirPath()+"/x11-activate-probe",{title});
            const bool finished=sender.waitForFinished(5000);
            const auto output=QString::fromUtf8(sender.readAllStandardOutput()).trimmed();
            qInfo().noquote()<<"x11-activate-probe"<<title<<":"<<output;
            return finished && sender.exitCode()==0 && output.startsWith("sent ");
        };
        QTest::qWait(300);
        QVERIFY(clientB->hasActiveFocus() && !clientA->hasActiveFocus());
        QVERIFY(!first(manager,"Native Probe X11A").value("active").toBool());
        QVERIFY(activate("Native Probe X11A"));
        QTRY_VERIFY2_WITH_TIMEOUT(clientA->hasActiveFocus(),"The X11 window that asked did not come forward",4000);
        QVERIFY(first(manager,"Native Probe X11A").value("active").toBool());
        QTRY_VERIFY(QJsonDocument::fromJson(QDBusReply<QString>(a.call("InputState")).value().toUtf8()).object()
                        .value("activeWindow").toBool());
        // With the desktop in front, a request never takes the keyboard (focus-stealing prevention).
        QVERIFY(manager.activateDesktop());
        QTRY_VERIFY(manager.desktopActive());
        QVERIFY(activate("Native Probe X11B"));
        QTest::qWait(500);
        QVERIFY(manager.desktopActive());
        QVERIFY(!clientB->hasActiveFocus());
    }
    void x11WindowsMoveAndResizeFromTheirOwnFrame()
    {
        // Steam draws its own title bar and edges and asks the window manager to move or resize it
        // (_NET_WM_MOVERESIZE) when one is dragged. Lily Hewitt's laptop logged "Requested resize of
        // window ... but we don't have a click serial for it" (2026-11-13). A drag on the window's own
        // frame must move or resize it, following the pointer while the button is held.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QVERIFY2(QTest::qWaitFor([&]{ return scene.x11.ready() || scene.x11.state()=="failed"; },12000),
                 "Private X11 startup timed out");
        auto &manager=*scene.manager;
        QVERIFY(QDir().mkpath(scene.files.path()+"/applications"));
        QFile entry(scene.files.path()+"/applications/x11m.desktop");
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Desktop Entry]\nType=Application\nName=X11M\nExec=/usr/bin/env QT_QPA_PLATFORM=xcb "+
            ("\""+QCoreApplication::applicationDirPath()+"/native-probe\" X11M").toUtf8()+"\n");
        entry.close();
        auto *catalog=qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QTRY_VERIFY(catalog->ready());
        const auto cleanup=qScopeGuard([&]{
            QDBusInterface api("org.frankenstein.NativeProbeX11M","/Probe","org.frankenstein.NativeProbe");
            if(api.isValid()) api.call("Finish");
        });
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) capture(scene.view,"native-x11-moveresize-failure.png");
        });
        manager.launchApplication("x11m.desktop");
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11M").isEmpty(),10000);
        const auto id=first(manager,"Native Probe X11M").value("id").toULongLong();
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        QDBusInterface api("org.frankenstein.NativeProbeX11M","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        manager.moveWindow(id,200,150);
        manager.resizeWindow(id,360,260);
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),360);
        const auto request=[&](const QString &kind) {
            QProcess sender;
            auto environment=scene.childEnvironment();
            scene.x11.applyTo(environment);
            sender.setProcessEnvironment(environment);
            sender.start(QCoreApplication::applicationDirPath()+"/x11-activate-probe",{"Native Probe X11M",kind,"0","0"});
            const bool ok=sender.waitForFinished(5000) && sender.exitCode()==0;
            qInfo()<<"x11-activate-probe"<<kind<<sender.readAllStandardOutput().trimmed()<<"presses"
                   <<QDBusReply<int>(api.call("MousePresses")).value();
            return ok;
        };
        const auto drag=[&](QPoint from,QPoint by,const QString &kind) {
            QTest::mouseMove(&scene.view,from);
            QTest::qWait(60);
            QTest::mousePress(&scene.view,Qt::LeftButton,{},from);
            QTest::qWait(150);
            if(!request(kind)) return false;
            QTest::qWait(150);
            for(int step=1;step<=8;++step) QTest::mouseMove(&scene.view,from+by*step/8,15);
            QTest::qWait(100);
            QTest::mouseRelease(&scene.view,Qt::LeftButton,{},from+by,15);
            return true;
        };
        // Its own "title bar": a press near the top of its content.
        const auto x=first(manager,"Native Probe X11M").value("x").toInt(), y=first(manager,"Native Probe X11M").value("y").toInt();
        QVERIFY(drag(client->mapToScene(client->mapFromSurface(QPointF(150,30))).toPoint(),QPoint(120,80),"move"));
        QTRY_VERIFY2(qAbs(first(manager,"Native Probe X11M").value("x").toInt()-(x+120))<=4 &&
                     qAbs(first(manager,"Native Probe X11M").value("y").toInt()-(y+80))<=4,
                     qPrintable(QString("moved to %1,%2 from %3,%4").arg(first(manager,"Native Probe X11M").value("x").toInt())
                                .arg(first(manager,"Native Probe X11M").value("y").toInt()).arg(x).arg(y)));
        // Its own bottom-right edge.
        const auto corner=client->mapToScene(client->mapFromSurface(QPointF(350,250))).toPoint();
        QVERIFY(drag(corner,QPoint(60,40),"size-br"));
        QTRY_VERIFY2(qAbs(QDBusReply<int>(api.call("Width")).value()-420)<=4 && qAbs(QDBusReply<int>(api.call("Height")).value()-300)<=4,
                     qPrintable(QString("size %1x%2").arg(QDBusReply<int>(api.call("Width")).value()).arg(QDBusReply<int>(api.call("Height")).value())));
    }
    void x11SupportStartsAgainAfterItStops()
    {
        // Every X11 application goes through one bridge. When it stopped during a session, it stayed
        // off until the next login, so Steam and games could not open again (found 2026-11-15). Now
        // it starts again (a few times at most), and the next X11 application opens.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QVERIFY2(QTest::qWaitFor([&]{ return scene.x11.ready() || scene.x11.state()=="failed"; },12000),
                 "Private X11 startup timed out");
        QCOMPARE(scene.x11.state(),QString("ready"));
        auto &manager=*scene.manager;
        QSignalSpy errors(&manager,&NativeManager::errorOccurred);
        const auto before=scene.x11.processId();
        QVERIFY(before>0);
        QVERIFY(::kill(pid_t(before),SIGKILL)==0);
        QTRY_VERIFY(errors.size()>=1);
        QVERIFY2(errors.first().first().toString().contains("is starting again"),qPrintable(errors.first().first().toString()));
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),15000);
        QVERIFY(scene.x11.processId()!=before);
        // The alert saying so is modal; OK it, as a person would.
        QTRY_VERIFY(manager.shellModal());
        QTest::keyClick(&scene.view,Qt::Key_Return);
        QTRY_VERIFY(!manager.shellModal());
        // An X11 application opens on the new bridge.
        QVERIFY(QDir().mkpath(scene.files.path()+"/applications"));
        QFile entry(scene.files.path()+"/applications/x11r.desktop");
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Desktop Entry]\nType=Application\nName=X11R\nExec=/usr/bin/env QT_QPA_PLATFORM=xcb "+
            ("\""+QCoreApplication::applicationDirPath()+"/native-probe\" X11R").toUtf8()+"\n");
        entry.close();
        auto *catalog=qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QTRY_VERIFY(catalog->ready());
        const auto cleanup=qScopeGuard([&]{
            QDBusInterface api("org.frankenstein.NativeProbeX11R","/Probe","org.frankenstein.NativeProbe");
            if(api.isValid()) api.call("Finish");
        });
        manager.launchApplication("x11r.desktop");
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11R").isEmpty(),10000);
        // It keeps starting again only so often: a bridge that stops over and over stays off.
        for(int restart=2; restart<=X11Bridge::maximumRestarts+1; ++restart) {
            QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),15000);
            QVERIFY(::kill(pid_t(scene.x11.processId()),SIGKILL)==0);
            QTRY_COMPARE_WITH_TIMEOUT(errors.size(),restart,5000);
        }
        QVERIFY(errors.last().first().toString().contains("Native Wayland applications remain available"));
        QTest::qWait(X11Bridge::maximumRestarts*1000+1500);
        QVERIFY(!scene.x11.ready() && !scene.x11.starting());
        QCOMPARE(scene.x11.state(),QString("failed"));
    }
    void x11GamesThatChangeTheResolutionGoFullScreenAndBack()
    {
        // Many games (older ones, Proton) switch to a smaller display mode for full screen. Xwayland
        // only pretends to, scaling the game's window, so the desktop's own screen never changes.
        // The game must cover the screen, come back to a window, and quit, with nothing crashing.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),12000);
        auto &manager=*scene.manager;
        const auto screen=scene.view.size();
        auto env=scene.childEnvironment();
        env.insert("SDL_VIDEO_DRIVER","x11");
        env.remove("WAYLAND_DISPLAY");
        LineProcess game;
        game.process.setProcessEnvironment(env);
        game.process.start(QCoreApplication::applicationDirPath()+"/relative-mouse-probe");
        const auto stop=qScopeGuard([&]{ if(game.process.state()!=QProcess::NotRunning){game.process.kill();game.process.waitForFinished(3000);} });
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()){
                qWarning()<<"Game"<<game.lines.join(" | ")<<"window"<<first(manager,"Relative Mouse Probe");
                capture(scene.view,"native-x11-mode-change-failure.png");}
        });
        QCOMPARE(game.next("ready",10000),QString("ready x11"));
        QVariantMap window;
        QTRY_VERIFY_WITH_TIMEOUT(!(window=first(manager,"Relative Mouse Probe")).isEmpty(),10000);
        const auto id=window.value("id").toULongLong();
        manager.activate(id);
        game.skip();
        game.process.write("exclusive\n");
        const auto requested=game.next("exclusive-requested",5000);
        QVERIFY2(!requested.isEmpty(),qPrintable(game.lines.join(" | ")));
        QVERIFY(!game.next("fullscreen-entered",5000).isEmpty());
        QTRY_VERIFY(first(manager,"Relative Mouse Probe").value("fullScreen").toBool());
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-x11-mode-change.png"));
        // It covers the screen, and the desktop's own screen is unchanged.
        auto *frame=visualItem(scene.view.contentItem(),"frame-"+QString::number(id));
        QVERIFY(frame);
        QCOMPARE(frame->position(),QPointF(0,0));
        QCOMPARE(scene.view.size(),screen);
        QCOMPARE(manager.primaryDisplayRect().size(),QSize(1120,760));
        // Back to a window, then quit.
        game.process.write("windowed\n");
        QVERIFY(!game.next("fullscreen-left",5000).isEmpty());
        QTRY_VERIFY(!first(manager,"Relative Mouse Probe").value("fullScreen").toBool());
        QCOMPARE(scene.view.size(),screen);
        game.process.write("quit\n");
        QVERIFY(game.process.waitForFinished(5000));
        QCOMPARE(game.process.exitCode(),0);
        QTRY_VERIFY(first(manager,"Relative Mouse Probe").isEmpty());
        QVERIFY(scene.x11.ready());
    }
    void x11ApplicationsAppearAsClassicWindows()
    {
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QVERIFY2(QTest::qWaitFor([&]{ return scene.x11.ready() || scene.x11.state()=="failed"; },12000),
                 "Private X11 startup timed out");
        QCOMPARE(scene.x11.state(),QString("ready"));
        QProcess denied;
        auto unauthorized=scene.childEnvironment();
        unauthorized.insert("XAUTHORITY","/dev/null");
        denied.setProcessEnvironment(unauthorized);
        denied.start("/usr/bin/xdpyinfo");
        QVERIFY(denied.waitForFinished(3000));
        QVERIFY2(denied.exitCode()!=0,"Private X11 server accepted a client without its cookie");
        auto &manager=*scene.manager;
        // Launch through the production application catalog/environment path.
        // The installed style retains the X11 app's own menu until an XID
        // global-menu association exists; Wayland clients still export menus.
        QVERIFY(QDir().mkpath(scene.files.path()+"/applications"));
        QFile entry(scene.files.path()+"/applications/x11-probe.desktop");
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Desktop Entry]\nType=Application\nName=X11 Probe\nExec=/usr/bin/env QT_QPA_PLATFORM=xcb " +
            ("\""+QCoreApplication::applicationDirPath()+"/native-probe\" X11").toUtf8()+"\n");
        entry.close();
        auto *catalog=qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QTRY_VERIFY(catalog->ready());
        manager.launchApplication("x11-probe.desktop");
        const auto cleanup=qScopeGuard([&]{
            QDBusInterface api("org.frankenstein.NativeProbeX11","/Probe","org.frankenstein.NativeProbe");
            if(api.isValid()) api.call("Finish");
        });
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) capture(scene.view,"native-x11-failure.png");
        });
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe X11").isEmpty(),10000);
        const auto window=first(manager,"Native Probe X11");
        qInfo()<<"X11 window"<<window;
        const auto id=window.value("id").toULongLong();
        QDBusInterface api("org.frankenstein.NativeProbeX11","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        manager.moveWindow(id,160,110);
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-x11-window.png"));
        const auto point=client->mapToScene(client->mapFromSurface(QPointF(120,120))).toPoint();
        QTest::mouseMove(&scene.view,point);
        QTest::qWait(60);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
        QTRY_VERIFY(QDBusReply<int>(api.call("MousePresses")).value()>0);
        qInfo()<<"X11 click at"<<QDBusReply<int>(api.call("LastX")).value()<<QDBusReply<int>(api.call("LastY")).value();
        QVERIFY(typeAscii(&scene.view,"platinum"));
        QTRY_COMPARE(QDBusReply<QString>(api.call("Text")).value(),QString("platinum"));
        QVERIFY2(QDBusReply<bool>(api.call("LocalMenuVisible")).value(),
                 "X11 application's menu disappeared without a usable global menu");
        api.call("ShowFileMenu");
        QTRY_VERIFY(QDBusReply<bool>(api.call("FileMenuVisible")).value());
        QTest::qWait(100);
        QVERIFY(capture(scene.view,"native-x11-menu.png"));
        QTest::keyClick(&scene.view,Qt::Key_Down);
        QTest::keyClick(&scene.view,Qt::Key_Return);
        QTRY_COMPARE(QDBusReply<int>(api.call("Counter")).value(),1);
        manager.resizeWindow(id,480,300);
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),480);
        QTRY_COMPARE(QDBusReply<int>(api.call("Height")).value(),300);
        manager.shade(id);
        QTRY_VERIFY(first(manager,"Native Probe X11").value("collapsed").toBool());
        manager.shade(id);
        QTRY_VERIFY(!first(manager,"Native Probe X11").value("collapsed").toBool());
        api.call("SetFullScreen",true);
        QTRY_VERIFY(first(manager,"Native Probe X11").value("fullScreen").toBool());
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(),scene.view.width());
        api.call("SetFullScreen",false);
        QTRY_VERIFY(!first(manager,"Native Probe X11").value("fullScreen").toBool());
        // An X11 minimize button (Steam's could not minimize: Lily Hewitt, 2026-10-22) hides the
        // application, as Hide does; activating it shows the window again.
        api.call("Minimize");
        QTRY_VERIFY(!first(manager,"Native Probe X11").value("visible").toBool());
        manager.activate(id);
        QTRY_VERIFY(first(manager,"Native Probe X11").value("visible").toBool());
        api.call("VetoClose",true);
        manager.closeWindow(id);
        QTRY_COMPARE(QDBusReply<int>(api.call("CloseRequests")).value(),1);
        QVERIFY(!first(manager,"Native Probe X11").isEmpty());
        api.call("VetoClose",false);
        manager.closeWindow(id);
        QTRY_VERIFY_WITH_TIMEOUT(first(manager,"Native Probe X11").isEmpty(),5000);
    }
    void applicationMenuRetiresClosedX11GamesButKeepsLiveNativeApps_data()
    {
        QTest::addColumn<bool>("x11");
        QTest::newRow("native Wayland") << false;
        QTest::newRow("shared X11 bridge") << true;
    }
    void applicationMenuRetiresClosedX11GamesButKeepsLiveNativeApps()
    {
        QFETCH(bool, x11);
        NativeScene scene;
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(), 10000);
        auto &manager = *scene.manager;
        auto environment = scene.childEnvironment();
        if (x11) environment.insert("QT_QPA_PLATFORM", "xcb");
        QProcess game, survivor;
        game.setProcessEnvironment(environment);
        survivor.setProcessEnvironment(environment);
        const auto cleanup = qScopeGuard([&] {
            for (auto *process : {&game, &survivor})
                if (process->state() != QProcess::NotRunning) {
                    process->kill(); process->waitForFinished(3000);
                }
        });
        const auto contains = [&](qulonglong id) {
            for (const auto &value : manager.applications())
                if (value.toMap().value("id").toULongLong() == id) return true;
            return false;
        };
        const auto application = [&](qulonglong window) {
            return manager.policyState().windows.at({window}).application.value;
        };
        const auto name = [&](qulonglong id) {
            for (const auto &value : manager.applications())
                if (value.toMap().value("id").toULongLong() == id) return value.toMap().value("name").toString();
            return QString();
        };
        game.start(QCoreApplication::applicationDirPath() + "/native-probe",
                   {"GameLifetime", "--app-id=steam_app_999001", "--two-windows"});
        QTRY_VERIFY(!first(manager, "Native Probe GameLifetime").isEmpty());
        const auto gameWindow = first(manager, "Native Probe GameLifetime").value("id").toULongLong();
        const auto gameApplication = application(gameWindow);
        QTRY_VERIFY(!first(manager, "steam_app_999001 second").isEmpty());
        const auto extraWindow = first(manager, "steam_app_999001 second").value("id").toULongLong();
        QCOMPARE(application(extraWindow), gameApplication);
        QTRY_COMPARE(name(gameApplication), QString("Native Probe GameLifetime"));
        survivor.start(QCoreApplication::applicationDirPath() + "/native-probe", {"SurvivorLifetime"});
        QTRY_VERIFY(!first(manager, "Native Probe SurvivorLifetime").isEmpty());
        const auto survivorWindow = first(manager, "Native Probe SurvivorLifetime").value("id").toULongLong();
        const auto survivorApplication = application(survivorWindow);
        QVERIFY(gameApplication != survivorApplication);
        auto *gameItem = qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(), "client-" + QString::number(gameWindow)));
        auto *survivorItem = qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(), "client-" + QString::number(survivorWindow)));
        QVERIFY(gameItem && survivorItem);
        // This is the important distinction: unrelated X11 apps use ONE live
        // Wayland peer, unlike the independently connected native clients.
        QCOMPARE(gameItem->surface()->client() == survivorItem->surface()->client(), x11);
        QCOMPARE(first(manager, "Native Probe GameLifetime").value("viaX11Bridge").toBool(), x11);
        QDBusInterface a("org.frankenstein.NativeProbeGameLifetime", "/Probe", "org.frankenstein.NativeProbe");
        QDBusInterface b("org.frankenstein.NativeProbeSurvivorLifetime", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(a.isValid() && b.isValid());
        manager.closeWindow(extraWindow);
        QTRY_VERIFY(first(manager, "steam_app_999001 second").isEmpty());
        QVERIFY(contains(gameApplication)); // Closing one window is not the last window.
        QCOMPARE(game.state(), QProcess::Running);
        manager.activate(gameWindow);
        a.asyncCall("SetTitle", QString("Fixture Adventure"));
        QTRY_VERIFY(!first(manager, "Fixture Adventure").isEmpty());
        QTRY_COMPARE(name(gameApplication), QString("Fixture Adventure"));
        QTRY_COMPARE(manager.activeApplication(), QString("Fixture Adventure"));
        QVERIFY(capture(scene.view, x11 ? "native-x11-game-named.png" : "native-wayland-game-named.png"));
        a.call("VetoClose", true);
        manager.closeWindow(gameWindow);
        QTRY_COMPARE(QDBusReply<int>(a.call("CloseRequests")).value(), 1);
        QVERIFY(contains(gameApplication)); // A refused close never retires an app.
        a.call("VetoClose", false);
        a.asyncCall("Finish");
        QTRY_COMPARE(game.state(), QProcess::NotRunning);
        QTRY_VERIFY(first(manager, "Fixture Adventure").isEmpty());
        QTRY_VERIFY2(!contains(gameApplication), "Closed game remains in the Application menu while the X11 bridge is alive");
        QVERIFY(contains(survivorApplication));
        QVERIFY(scene.x11.ready());
        b.asyncCall("HideWithoutQuitting");
        QTRY_VERIFY(first(manager, "Native Probe SurvivorLifetime").isEmpty());
        QCOMPARE(survivor.state(), QProcess::Running);
        if (x11) QTRY_VERIFY(!contains(survivorApplication));
        else QVERIFY(contains(survivorApplication)); // Classic windowless native app.
        b.asyncCall("ShowAgain");
        QTRY_VERIFY(!first(manager, "Native Probe SurvivorLifetime").isEmpty());
        const auto restoredWindow = first(manager, "Native Probe SurvivorLifetime").value("id").toULongLong();
        const auto restoredApplication = application(restoredWindow);
        QCOMPARE(restoredApplication == survivorApplication, !x11);
        manager.activate(restoredWindow);
        auto *restored = visualItem(scene.view.contentItem(), "client-" + QString::number(restoredWindow));
        QVERIFY(restored);
        QTRY_VERIFY(restored->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view, "still running"));
        QTRY_COMPARE(QDBusReply<QString>(b.call("Text")).value(), QString("still running"));
        b.asyncCall("Finish");
        QTRY_COMPARE(survivor.state(), QProcess::NotRunning);
        QTRY_VERIFY(!contains(restoredApplication));
        QTRY_COMPARE(manager.applications().size(), 1); // Finder survives.
        QVERIFY(scene.x11.ready());
        QVERIFY(capture(scene.view, x11 ? "native-x11-game-retired.png" : "native-wayland-app-retired.png"));
    }
    void x11OpenGLPresentsFramesAndShutsDownWithTheDesktop()
    {
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        QVERIFY(QFileInfo::exists("/usr/bin/glxgears"));
        QProcess gears;
        QString display;
        const auto cleanup=qScopeGuard([&]{
            if(gears.state()!=QProcess::NotRunning){gears.kill();gears.waitForFinished(3000);}
        });
        {
            NativeScene scene;
            QVERIFY(scene.show());
            QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
            display=scene.x11.display();
            gears.setProcessEnvironment(scene.childEnvironment());
            gears.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/x11-glx-stderr.txt");
            gears.setStandardOutputFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/x11-glx-stdout.txt");
            gears.start("/usr/bin/glxgears",{"-info"});
            QVERIFY(gears.waitForStarted());
            QTRY_VERIFY_WITH_TIMEOUT(!first(*scene.manager,"glxgears").isEmpty(),8000);
            const auto window=first(*scene.manager,"glxgears");
            auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+window.value("id").toString()));
            QVERIFY(client && client->surface());
            QWaylandSurfaceGrabber grabber(client->surface());
            QImage image;
            QObject::connect(&grabber,&QWaylandSurfaceGrabber::success,&grabber,[&](const QImage &value){image=value;});
            QTest::qWait(300);
            grabber.grab();
            QTRY_VERIFY(!image.isNull());
            // An actual GLX frame must contain the red and green gears, not
            // merely a mapped title bar or a black/failed GPU buffer.
            int red=0,green=0;
            const auto colors=image.convertToFormat(QImage::Format_RGB32);
            for(int y=0;y<colors.height();++y)for(int x=0;x<colors.width();++x){
                const auto color=colors.pixel(x,y);
                red+=qRed(color)>80 && qRed(color)>2*qGreen(color) && qRed(color)>2*qBlue(color);
                green+=qGreen(color)>50 && qGreen(color)>2*qRed(color) && qGreen(color)>2*qBlue(color);
            }
            QVERIFY2(red>100 && green>100,"GLX did not present the expected coloured gear pixels");
            QVERIFY(image.save(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/native-x11-glx-buffer.png"));
            QVERIFY(capture(scene.view,"native-x11-glx.png"));
            // Leave the owned X client connected: production teardown must end
            // it after the renderer joins, without a server leak or a hang.
        }
        QTRY_COMPARE_WITH_TIMEOUT(gears.state(),QProcess::NotRunning,5000);
        QVERIFY(!QFileInfo::exists("/tmp/.X11-unix/X"+display.mid(1)));
    }
    void vulkanPresentsRealFramesAndSurvivesWindowChanges_data()
    {
        QTest::addColumn<bool>("x11");
        QTest::addColumn<bool>("displayLoss");
        QTest::addColumn<bool>("preferSdr");
        QTest::addColumn<int>("prefer"); // VkFormat the client asks for first, 0: Qt's default
        QTest::newRow("Wayland") << false << false << false << 0;
        QTest::newRow("X11") << true << false << false << 0;
        QTest::newRow("WaylandDisplayLoss") << false << true << false << 0;
        QTest::newRow("X11DisplayLoss") << true << true << false << 0;
        // Controlled comparison, not a replacement for default-format coverage.
        QTest::newRow("WaylandSdr") << false << false << true << 0;
        QTest::newRow("WaylandSdrDisplayLoss") << false << true << true << 0;
        // RADV's default order sometimes put these first: the compositor imported
        // them, but Qt 6.12's scene graph has no shader for them (blank window).
        QTest::newRow("WaylandPrefersFloat16") << false << false << false << 97; // R16G16B16A16_SFLOAT
        QTest::newRow("WaylandPrefersUnorm16") << false << false << false << 91; // R16G16B16A16_UNORM
    }
    void vulkanPresentsRealFramesAndSurvivesWindowChanges()
    {
        QFETCH(bool,x11);
        QFETCH(bool,displayLoss);
        QFETCH(bool,preferSdr);
        QFETCH(int,prefer);
        if(x11 && X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        const auto label=QString(x11 ? "X11" : "Wayland")+(displayLoss ? "Loss" : "")+(preferSdr ? "Sdr" : "")+
                         (prefer ? "Prefers"+QString::number(prefer) : QString());
        const auto evidence=qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR");
        const auto stderrPath=evidence+"/vulkan-"+label+"-stderr.txt";
        QProcess probe;
        const auto expectExit=[&](const QString &stage) {
            const bool exited=QTest::qWaitFor([&]{return probe.state()==QProcess::NotRunning;},5000);
            if(!exited) {
                printThreadWaits(probe.processId());
                if(qEnvironmentVariable("FRANKENSTEIN_VULKAN_DIAGNOSTICS")=="1") {
                    QProcess debugger;
                    auto environment=QProcessEnvironment::systemEnvironment();
                    environment.insert("DEBUGINFOD_URLS","");
                    debugger.setProcessEnvironment(environment);
                    debugger.setStandardOutputFile(evidence+"/vulkan-"+label+"-"+stage+"-stack.txt");
                    debugger.setStandardErrorFile(evidence+"/vulkan-"+label+"-"+stage+"-gdb.txt");
                    debugger.start("gdb",{"-p",QString::number(probe.processId()),"-batch","-nx",
                        "-ex","set debuginfod enabled off","-ex","thread apply all bt 20"});
                    if(!debugger.waitForFinished(3000)){debugger.kill();debugger.waitForFinished(1000);}
                }
            }
            return exited;
        };
        const auto cleanup=qScopeGuard([&]{
            if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}
        });
        {
            NativeScene scene;
            QVERIFY(scene.show());
            WireTrace wire(scene.compositor);
            const auto failedCapture=qScopeGuard([&]{
                if(QTest::currentTestFailed()) {
                    capture(scene.view,"native-vulkan-"+label+"-failure.png");
                    wire.print();
                }
            });
            if(x11) QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
            auto environment=scene.childEnvironment();
            environment.insert("QT_QPA_PLATFORM",x11 ? "xcb" : "wayland");
            environment.insert("QT_LOGGING_RULES","qt.vulkan=true");
            probe.setProcessEnvironment(environment);
            probe.setStandardErrorFile(stderrPath);
            QStringList probeArguments{label};
            if(preferSdr)probeArguments<<"--sdr";
            if(prefer)probeArguments<<"--prefer="+QString::number(prefer);
            probe.start(QCoreApplication::applicationDirPath()+"/vulkan-probe",probeArguments);
            QVERIFY(probe.waitForStarted());
            // The exact same ASan probe took 22.6 s to create its Vulkan
            // instance on plain owned Sway with the KDE platform theme, before
            // constructing a window (development receipts, 2026-10-21). Its
            // earlier 13.6 s measurement was not a reliable upper bound.
            // Budget instrumented initialization separately; mapping, actual
            // frames, input, resize and teardown retain their own assertions.
#if defined(__SANITIZE_ADDRESS__)
            constexpr int initializationTimeout = 35000;
#else
            constexpr int initializationTimeout = 20000;
#endif
            QTRY_VERIFY_WITH_TIMEOUT(bytes(stderrPath).contains("Startup show returned at"), initializationTimeout);
            const auto title="Vulkan Probe "+label;
            auto &manager=*scene.manager;
            QTRY_VERIFY_WITH_TIMEOUT(!first(manager,title).isEmpty(),8000);
            const auto id=first(manager,title).value("id").toULongLong();
            QPointer<QWaylandQuickShellSurfaceItem> client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            QVERIFY(client && client->surface());
            const auto api="org.frankenstein.VulkanProbe"+label;
            const auto invoke=[&](const QString &endpoint,const QString &method,const QVariantList &arguments=QVariantList{}) {
                auto message=QDBusMessage::createMethodCall(endpoint,"/Probe","org.frankenstein.VulkanProbe",method);
                message.setArguments(arguments);
                return QDBusConnection::sessionBus().asyncCall(message,2000);
            };
            const auto value=[&](const QString &endpoint,const QString &method) {
                // Rendering/presentation can wait on the compositor. Keep its
                // event loop servicing Wayland while inspecting the GPU client.
                const auto pending=invoke(endpoint,method);
                if(!QTest::qWaitFor([&]{return pending.isFinished();},2000))return QVariant{};
                const auto message=pending.reply();
                return message.type()==QDBusMessage::ReplyMessage ? message.arguments().value(0) : QVariant{};
            };
            QCOMPARE(value(api,"Backend").toString(),QString(x11 ? "xcb" : "wayland"));
            if(x11) {
                // DRI3 1.4 syncobj release points die with Xwayland; the desktop's
                // Xwayland launcher keeps X11 clients on implicit sync instead.
                const auto dri3=value(api,"Dri3Version").toString();
                qInfo()<<"Vulkan"<<label<<"DRI3 offered"<<dri3;
                QVERIFY2(dri3.startsWith("1.") && dri3.mid(2).toInt()<4,
                         qPrintable("Private Xwayland offered DRI3 '"+dri3+"' (syncobj path)"));
            }
            QTRY_VERIFY(value(api,"FrameCount").toInt()>=3);
            if(!x11) {
                // VkFormat 70-97 are 16 bits per channel. The compositor must not
                // advertise formats its scene graph cannot draw.
                const auto chosen=value(api,"ColorFormat").toInt();
                qInfo()<<"Vulkan"<<label<<"colour format"<<chosen;
                QVERIFY2(chosen>0 && (chosen<70 || chosen>97),
                         qPrintable("Wayland client was offered undrawable VkFormat "+QString::number(chosen)));
            }
            qInfo()<<"Vulkan"<<label<<"GPU"<<value(api,"Device").toString()
                   <<"API"<<value(api,"ApiVersion").toString();
            QVERIFY2(client && client->surface(),"Vulkan client disappeared during initialization");
            qInfo()<<"Vulkan buffer"<<client->view()->currentBuffer().bufferType()
                   <<"format"<<client->view()->currentBuffer().bufferFormatEgl()
                   <<"size"<<client->surface()->bufferSize();
            const auto grab=[&] {
                if(!client || !client->surface())return QImage{};
                // Inspect what the user sees. Qt 6.12's direct buffer grabber
                // dereferences a null OpenGL texture for this Vulkan buffer
                // path; the composed desktop readback handles the QSG texture.
                const auto image=scene.view.grabWindow();
                if(image.isNull())return image;
                const auto area=client->mapRectToScene(client->boundingRect());
                const qreal ratio=qreal(image.width())/scene.view.width();
                const auto pixels=QRectF(area.topLeft()*ratio,area.size()*ratio).toAlignedRect();
                return image.copy(pixels.intersected(image.rect()));
            };
            const auto colors=[&](const QImage &image,int phase) {
                if(image.width()<100 || image.height()<100)return false;
                const auto left=image.pixelColor(image.width()/4,image.height()/2);
                const auto right=image.pixelColor(image.width()*3/4,image.height()/2);
                const bool leftOk=phase ? left.red()>100 && left.red()>2*left.green()
                                        : left.green()>100 && left.green()>2*left.red();
                return leftOk && right.blue()>100 && right.blue()>2*right.red() && right.blue()>2*right.green();
            };
            QImage frame;
            QTRY_VERIFY(colors(frame=grab(),0));
            QVERIFY(frame.save(evidence+"/native-vulkan-"+label+"-content.png"));
            QVERIFY(capture(scene.view,"native-vulkan-"+label+".png"));
            if(!displayLoss) {
                const auto before=value(api,"FrameCount").toInt();
                invoke(api,"SetPhase",{1});
                QTRY_VERIFY(colors(frame=grab(),1));
                QVERIFY(value(api,"FrameCount").toInt()>before);
                manager.resizeWindow(id,500,320);
                QTRY_COMPARE(value(api,"Width").toInt(),500);
                QTRY_COMPARE(value(api,"Height").toInt(),320);
                QTRY_VERIFY(value(api,"SwapchainCount").toInt()>=2);
                QTRY_VERIFY(colors(frame=grab(),1));
                invoke(api,"SetFullScreen",{true});
                QTRY_VERIFY(first(manager,title).value("fullScreen").toBool());
                QTRY_COMPARE(value(api,"Width").toInt(),scene.view.width());
                QTRY_COMPARE(value(api,"Height").toInt(),scene.view.height());
                QTRY_VERIFY(colors(frame=grab(),1));
                invoke(api,"SetFullScreen",{false});
                QTRY_VERIFY(!first(manager,title).value("fullScreen").toBool());
                QTRY_COMPARE(value(api,"Width").toInt(),500);
                QTRY_VERIFY(colors(frame=grab(),1));
                manager.closeWindow(id);
                QVERIFY2(expectExit("normal-close"),"Vulkan client did not exit after its close request");
                QCOMPARE(probe.exitStatus(),QProcess::NormalExit);
                QCOMPARE(probe.exitCode(),0);
                QTRY_VERIFY(first(manager,title).isEmpty());
            }
            // Display-loss rows leave this verified, presenting client alive.
            // Normal rows independently require successful window operations
            // and clean close. Each row needs only one Vulkan initialization.
        }
        QVERIFY2(expectExit("retirement"),"Connected Vulkan client remained alive after display teardown");
        const auto errors=bytes(stderrPath);
        QVERIFY2(!errors.contains("AddressSanitizer") && !errors.contains("runtime error:"),qPrintable(stderrPath));
    }
    void clipboardPicturesTravelBetweenX11AndWayland()
    {
        // A screenshot copied to the clipboard and pasted into an X11 application (Discord and
        // Steam chat often run over X11), and a picture copied in one pasted into a Wayland one.
        // The X11 documentation listed rich clipboard formats as not qualified.
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        QProcess x11,wayland;
        const auto cleanup=qScopeGuard([&]{
            for(auto *process:{&x11,&wayland})if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(3000);}
        });
        auto environment=scene.childEnvironment();
        environment.insert("QT_QPA_PLATFORM","xcb");
        x11.setProcessEnvironment(environment);
        x11.start(QCoreApplication::applicationDirPath()+"/native-probe",{"PicX"});
        QVERIFY(x11.waitForStarted());
        wayland.setProcessEnvironment(scene.childEnvironment());
        wayland.start(QCoreApplication::applicationDirPath()+"/native-probe",{"PicW"});
        QVERIFY(wayland.waitForStarted());
        auto &manager=*scene.manager;
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe PicX").isEmpty(),10000);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe PicW").isEmpty(),10000);
        QDBusInterface x("org.frankenstein.NativeProbePicX","/Probe","org.frankenstein.NativeProbe");
        QDBusInterface w("org.frankenstein.NativeProbePicW","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(x.isValid() && w.isValid());
        const auto focus=[&](const QString &title) {
            const auto id=first(manager,title).value("id").toULongLong();
            manager.activate(id);
            auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            if(!client)return false;
            const auto point=client->mapToScene(client->mapFromSurface(QPointF(120,120))).toPoint();
            QTest::mouseMove(&scene.view,point);
            QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
            return QTest::qWaitFor([&]{return client->hasActiveFocus();},2000);
        };
        // As in the text test: the read needs the desktop to keep serving the transfer.
        const auto picture=[&](QDBusInterface &api) {
            QDBusPendingReply<QString> reply=api.asyncCall("ClipboardImage");
            if (!QTest::qWaitFor([&]{return reply.isFinished();},4000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        // Wayland to X11: a 300x200 screenshot-sized picture.
        QVERIFY(focus("Native Probe PicW"));
        w.call("SetClipboardImage",300,200,"#3366cc");
        QTRY_COMPARE_WITH_TIMEOUT(picture(w),QString("300x200 #3366cc"),3000);
        QVERIFY(focus("Native Probe PicX"));
        QTRY_COMPARE_WITH_TIMEOUT(picture(x),QString("300x200 #3366cc"),5000);
        // X11 to Wayland.
        x.call("SetClipboardImage",120,90,"#cc3311");
        QTRY_COMPARE_WITH_TIMEOUT(picture(x),QString("120x90 #cc3311"),3000);
        QVERIFY(focus("Native Probe PicW"));
        QTRY_COMPARE_WITH_TIMEOUT(picture(w),QString("120x90 #cc3311"),5000);
        x.call("Finish"); w.call("Finish");
    }
    void clipboardTextTravelsBetweenX11AndWayland()
    {
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        NativeScene scene;
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        QProcess x11,wayland;
        const auto cleanup=qScopeGuard([&]{
            for(auto *process:{&x11,&wayland})if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(3000);}
        });
        auto environment=scene.childEnvironment();
        environment.insert("QT_QPA_PLATFORM","xcb");
        environment.insert("QT_PLUGIN_PATH",QCoreApplication::applicationDirPath()+"/plugins");
        environment.insert("QT_STYLE_OVERRIDE","Frankenstein");
        x11.setProcessEnvironment(environment);
        x11.start(QCoreApplication::applicationDirPath()+"/native-probe",{"ClipX"});
        QVERIFY(x11.waitForStarted());
        wayland.setProcessEnvironment(scene.childEnvironment());
        wayland.start(QCoreApplication::applicationDirPath()+"/native-probe",{"ClipW"});
        QVERIFY(wayland.waitForStarted());
        auto &manager=*scene.manager;
        QTRY_VERIFY(!first(manager,"Native Probe ClipX").isEmpty());
        QTRY_VERIFY(!first(manager,"Native Probe ClipW").isEmpty());
        QDBusInterface x("org.frankenstein.NativeProbeClipX","/Probe","org.frankenstein.NativeProbe");
        QDBusInterface w("org.frankenstein.NativeProbeClipW","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(x.isValid() && w.isValid());
        const auto focus=[&](const QString &title) {
            const auto id=first(manager,title).value("id").toULongLong();
            manager.activate(id);
            auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            if(!client)return false;
            const auto point=client->mapToScene(client->mapFromSurface(QPointF(120,120))).toPoint();
            QTest::mouseMove(&scene.view,point);
            QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
            return QTest::qWaitFor([&]{return client->hasActiveFocus();},2000);
        };
        const auto paste=[&] {
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier,29);
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_V,Qt::ControlModifier,47);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_V,Qt::ControlModifier,47);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,Qt::NoModifier,29);
        };
        const auto text=[&](QDBusInterface &api) {
            // Clipboard reads need the compositor to service the pipe transfer.
            // A blocking inspection call can deadlock against the client's
            // synchronous clipboard read and make a valid transfer time out.
            QDBusPendingReply<QString> reply=api.asyncCall("Text");
            if (!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        QVERIFY(focus("Native Probe ClipX"));
        x.call("SetClipboard",QString("X11 clipboard → Wayland ✓"));
        QTest::qWait(100);
        QVERIFY(focus("Native Probe ClipW"));
        paste();
        QTRY_COMPARE(text(w),QString("X11 clipboard → Wayland ✓"));
        w.call("SetClipboard",QString("Wayland clipboard → X11 ✓"));
        QTest::qWait(100);
        QVERIFY(focus("Native Probe ClipX"));
        // Command-V reaches the X11 program as Control-V, through the bridge.
        commandKey(&scene.view,Qt::Key_V,47);
        QTRY_COMPARE(text(x),QString("Wayland clipboard → X11 ✓"));
        x.call("Finish");w.call("Finish");
        QTRY_COMPARE(x11.state(),QProcess::NotRunning);
        QTRY_COMPARE(wayland.state(),QProcess::NotRunning);
    }
    void copyAndPasteTravelBetweenRealBrowsers_data()
    {
        QTest::addColumn<bool>("fromChromium");
        QTest::addColumn<QString>("keys"); // control, command, or menu (Edit menu commands)
        QTest::newRow("Chromium to Firefox, Control") << true << "control";
        QTest::newRow("Firefox to Chromium, Control") << false << "control";
        QTest::newRow("Chromium to Firefox, Command") << true << "command";
        QTest::newRow("Firefox to Chromium, Command") << false << "command";
        QTest::newRow("Chromium to Firefox, Edit menu") << true << "menu";
        QTest::newRow("Firefox to Chromium, Edit menu") << false << "menu";
    }
    void copyAndPasteTravelBetweenRealBrowsers()
    {
        QFETCH(bool,fromChromium);
        QFETCH(QString,keys);
        const bool command=keys=="command";
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        const auto profile=scene.files.path()+"/profile";
        const auto home=scene.files.path()+"/home";
        QVERIFY(QDir().mkpath(home));
        QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
        QFile preferences(profile+"/browsers/firefox/prefs.js");
        QVERIFY(preferences.open(QIODevice::WriteOnly));
        preferences.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                          "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                          "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                          "user_pref(\"extensions.enabledScopes\",1);\n"
                          "user_pref(\"extensions.autoDisableScopes\",15);\n"
                          "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n");
        preferences.close();
        // One owned page per role. The field fills the window so a click anywhere
        // below the toolbar lands in it; titles report state without reading the
        // clipboard from the test.
        const QString copied=QString::fromUtf8("Platinum clipboard ✓ %1").arg(fromChromium?"chromium":"firefox");
        const QByteArray source="<!doctype html><meta charset=utf-8><title>Loading copy source</title>"
            "<textarea style='position:fixed;left:0;top:0;width:100%;height:100%'>"+copied.toUtf8()+"</textarea>"
            "<script>const t=document.querySelector('textarea');"
            "setInterval(()=>{if(document.hasFocus()&&document.activeElement===t&&document.title==='PD Source ready')document.title='PD Source focused'},50);"
            "addEventListener('copy',()=>document.title='PD Copied '+t.value.substring(t.selectionStart,t.selectionEnd));"
            "addEventListener('load',()=>requestAnimationFrame(()=>requestAnimationFrame(()=>document.title='PD Source ready')))</script>";
        const QByteArray target="<!doctype html><meta charset=utf-8><title>Loading paste target</title>"
            "<textarea style='position:fixed;left:0;top:0;width:100%;height:100%'></textarea>"
            "<script>const t=document.querySelector('textarea');"
            "t.addEventListener('input',()=>document.title='PD Pasted '+t.value);"
            "setInterval(()=>{if(document.hasFocus()&&document.activeElement===t&&document.title==='PD Target ready')document.title='PD Target focused'},50);"
            "addEventListener('load',()=>requestAnimationFrame(()=>requestAnimationFrame(()=>document.title='PD Target ready')))</script>";
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost,0));
        connect(&server,&QTcpServer::newConnection,&server,[&] {
            while(auto *socket=server.nextPendingConnection()) {
                connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
                connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                    auto request=socket->property("request").toByteArray()+socket->readAll();
                    socket->setProperty("request",request);
                    if(!request.contains("\r\n\r\n"))return;
                    const auto body=request.startsWith("GET /target ")?target:source;
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: "+
                        QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                    socket->disconnectFromHost();
                });
            }
        });
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        QProcess chromium,firefox;
        const auto cleanup=qScopeGuard([&]{for(auto *browser:{&chromium,&firefox})
            if(browser->state()!=QProcess::NotRunning){browser->kill();browser->waitForFinished(3000);}});
        WireTrace wire(scene.compositor);
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            capture(scene.view,QString("native-browser-clipboard-failure-%1.png").arg(QTest::currentDataTag()).replace(' ','-').replace(',',""));
            qInfo()<<"Owned browser clipboard failure state"<<manager.snapshot();
            wire.print();}});
        const auto launch=[&](QProcess &browser,bool isChromium,const QString &path) {
            frankenstein::applications::LaunchPlan plan;
            plan.program=isChromium?"/usr/bin/chromium":"/usr/lib/firefox/firefox";
            plan.arguments=isChromium?QStringList{"--no-first-run","--no-default-browser-check","--new-window"}
                                     :QStringList{"--new-window"};
            plan.arguments<<QString("http://127.0.0.1:%1%2").arg(server.serverPort()).arg(path);
            QString failed;
            if(!prepareStyledApplication(plan,profile,failed)){qWarning().noquote()<<failed;return false;}
            auto environment=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
                QString::fromUtf8(scene.compositor.socketName()),profile,externalApplicationPlugins());
            scene.x11.applyTo(environment);
            environment.insert("HOME",home);
            if(!isChromium)environment.insert("MOZ_GTK_TITLEBAR_DECORATION","client");
            silenceFixtureAudio(environment,scene.files.path());
            browser.setProcessEnvironment(environment);
            browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+
                (isChromium?"/chromium-clipboard.txt":"/firefox-clipboard.txt"));
            browser.start(plan.program,plan.arguments);
            return browser.waitForStarted();
        };
        const auto findPrefix=[&](const QString &prefix) {
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(value.toMap().value("title").toString().startsWith(prefix))return value.toMap();
            return QVariantMap{};
        };
        auto &from=fromChromium?chromium:firefox;
        auto &to=fromChromium?firefox:chromium;
        QVERIFY(launch(from,fromChromium,"/source"));
        QVERIFY2(QTest::qWaitFor([&]{return !findPrefix("PD Source ready").isEmpty();},20000),
            "The copy source did not load");
        QVERIFY(launch(to,!fromChromium,"/target"));
        QVERIFY2(QTest::qWaitFor([&]{return !findPrefix("PD Target ready").isEmpty();},20000),
            "The paste target did not load");
        const auto sourceId=findPrefix("PD Source ready").value("id").toULongLong();
        const auto targetId=findPrefix("PD Target ready").value("id").toULongLong();
        const auto byId=[&](quint64 id) {
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(value.toMap().value("id").toULongLong()==id)return value.toMap();
            return QVariantMap{};
        };
        // Side by side, never overlapping: each move/resize is re-applied until
        // the window reports it (a just-mapped window can still be placed).
        const auto place=[&](quint64 id,int x) {
            return QTest::qWaitFor([&] {
                const auto now=byId(id);
                if(now.value("x").toInt()==x && now.value("y").toInt()==60 &&
                   now.value("width").toInt()==520 && now.value("height").toInt()==400)return true;
                manager.moveWindow(id,x,60);
                manager.resizeWindow(id,520,400);
                return false;
            },8000);
        };
        QVERIFY2(place(sourceId,20),qPrintable(QString("Source window was not placed: %1").arg(QString::fromUtf8(QJsonDocument::fromVariant(byId(sourceId)).toJson(QJsonDocument::Compact)))));
        QVERIFY2(place(targetId,580),qPrintable(QString("Target window was not placed: %1").arg(QString::fromUtf8(QJsonDocument::fromVariant(byId(targetId)).toJson(QJsonDocument::Compact)))));
        const auto item=[&](quint64 id){return qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(),"client-"+QString::number(id)));};
        QTRY_VERIFY(item(sourceId) && item(targetId));
        QTest::qWait(400);
        LineProcess driver;
        driver.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        driver.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        const auto click=[&](QWaylandQuickItem *client,QPointF surface) {
            const auto point=client->mapToScene(client->mapFromSurface(surface));
            if(!driver.send(QString("abs %1 %2 %3 %4").arg(qRound(point.x())).arg(qRound(point.y()))
                .arg(scene.view.width()).arg(scene.view.height()),"ok"))return false;
            QTest::qWait(50);
            return driver.send("button 272 1","ok") && driver.send("button 272 0","ok");
        };
        const auto chord=[&](Qt::Key key,uint code) {
            const auto modifier=command?Qt::MetaModifier:Qt::ControlModifier;
            const auto modifierKey=command?Qt::Key_Meta:Qt::Key_Control;
            const uint modifierCode=command?125:29;
            nativeKeyEvent(&scene.view,QEvent::KeyPress,modifierKey,modifier,modifierCode);
            nativeKeyEvent(&scene.view,QEvent::KeyPress,key,modifier,code);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,key,modifier,code);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,modifierKey,Qt::NoModifier,modifierCode);
        };
        // Shell items are clicked with the same real pointer.
        const auto clickItem=[&](const QString &name) {
            QQuickItem *target=nullptr;
            if(!QTest::qWaitFor([&]{target=visualItem(scene.view.contentItem(),name);
                return target && target->isVisible();},3000)) {
                qWarning().noquote()<<"Shell item not shown:"<<name<<(target?"(hidden)":"(missing)");
                return false;
            }
            const auto point=target->mapToScene(QPointF(target->width()/2,target->height()/2));
            if(!driver.send(QString("abs %1 %2 %3 %4").arg(qRound(point.x())).arg(qRound(point.y()))
                .arg(scene.view.width()).arg(scene.view.height()),"ok"))return false;
            QTest::qWait(50);
            return driver.send("button 272 1","ok") && driver.send("button 272 0","ok");
        };
        // File remains visible before Edit for applications without exported menus.
        const auto editMenu=[&](const QString &command) {
            if(!clickItem("bar-entry-2"))return false;
            QTest::qWait(150); // The menu's rows are laid out after it opens.
            // The chosen item blinks first (General Controls), then the menu closes.
            return clickItem("desktop-command-"+command) && QTest::qWaitFor([&]{return !manager.menuOpen();},3000);
        };
        // The bottom of each window is page content in both browsers.
        wire.mark("click source");
        const auto field=[&](quint64 id){const auto size=item(id)->surface()->destinationSize();
            return QPointF(size.width()/2.0,size.height()*0.8);};
        manager.activate(sourceId);
        QVERIFY(click(item(sourceId),field(sourceId)));
        QTRY_VERIFY(item(sourceId)->hasActiveFocus());
        QTRY_VERIFY2(!findPrefix("PD Source focused").isEmpty(),"The source field did not take focus");
        QTest::qWait(150);
        wire.mark("select all + copy");
        // Chromium exports its own menus; Firefox gets the desktop's Edit menu.
        if(keys=="menu" && !fromChromium) {
            QVERIFY(editMenu("edit-select-all"));
            QTest::qWait(150);
            QVERIFY(editMenu("edit-copy"));
        } else {
            chord(Qt::Key_A,30);
            QTest::qWait(100);
            chord(Qt::Key_C,46);
        }
        QTRY_VERIFY2(!findPrefix("PD Copied "+copied).isEmpty(),"The source browser did not copy its selection");
        if(keys=="menu" && !fromChromium) {
            // Edit > Show Clipboard shows what was copied, as Mac OS 9 did.
            QVERIFY(editMenu("show-clipboard"));
            QTRY_COMPARE(visualItem(scene.view.contentItem(),"clipboard-description")->property("text").toString(),
                         QString("Clipboard contents: text"));
            QTRY_COMPARE(visualItem(scene.view.contentItem(),"clipboard-text")->property("text").toString(),copied);
            QVERIFY(capture(scene.view,"clipboard-window.png"));
            QVERIFY(clickItem("clipboard-close"));
            QTRY_VERIFY(!visualItem(scene.view.contentItem(),"clipboard-window"));
        }
        QTest::qWait(150);
        wire.mark("click target");
        // As on Mac OS 9, a click on an inactive window only brings it forward.
        manager.activate(targetId);
        QTRY_VERIFY(item(targetId)->hasActiveFocus());
        QVERIFY(click(item(targetId),field(targetId)));
        QTRY_VERIFY(item(targetId)->hasActiveFocus());
        QTRY_VERIFY(!findPrefix("PD Target focused").isEmpty());
        QTest::qWait(150);
        wire.mark("paste");
        if(keys=="menu" && fromChromium)
            QVERIFY(editMenu("edit-paste"));
        else
            chord(Qt::Key_V,47);
        QTRY_VERIFY2_WITH_TIMEOUT(!findPrefix("PD Pasted "+copied).isEmpty(),
            "The target browser did not receive the copied text",5000);
        QVERIFY(capture(scene.view,QString("clipboard-%1-%2.png").arg(fromChromium?"chromium-to-firefox":"firefox-to-chromium",keys)));
        manager.closeWindow(targetId);
        manager.closeWindow(sourceId);
        QTRY_COMPARE_WITH_TIMEOUT(chromium.state(),QProcess::NotRunning,10000);
        QTRY_COMPARE_WITH_TIMEOUT(firefox.state(),QProcess::NotRunning,10000);
    }
    void terminalsCopyAndPasteWithCommandAndKeepControlCForInterrupt()
    {
        if (!QFileInfo::exists("/usr/bin/konsole")) QSKIP("Konsole is not installed.");
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        const auto evidence=qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR");
        const auto pasted=scene.files.path()+"/terminal-pasted.txt";
        const auto interrupted=scene.files.path()+"/terminal-interrupted.txt";
        QProcess probe,terminal;
        const auto cleanup=qScopeGuard([&]{for(auto *process:{&probe,&terminal})
            if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(3000);}});
        probe.setProcessEnvironment(scene.childEnvironment());
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"ClipT"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe ClipT").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeClipT","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        auto environment=scene.childEnvironment();
        environment.insert("HOME",scene.files.path()+"/home");
        QVERIFY(QDir().mkpath(environment.value("HOME")));
        terminal.setProcessEnvironment(environment);
        terminal.setStandardOutputFile(evidence+"/konsole-clipboard.txt");
        terminal.setStandardErrorFile(evidence+"/konsole-clipboard-stderr.txt");
        // An owned program: echo one pasted line to a file, then wait to be interrupted.
        terminal.start("/usr/bin/konsole",{"--separate","--nofork","--hide-menubar","--hide-tabbar","-e",
            "/usr/bin/python3","-I","-u","-c",
            "import sys,time; from pathlib import Path; print('PLATINUMMARKER ready',flush=True); "
            "Path(sys.argv[1]).write_text(input())\n"
            "try:\n time.sleep(60)\nexcept KeyboardInterrupt:\n Path(sys.argv[2]).write_text('interrupted'); time.sleep(60)",
            pasted,interrupted});
        QVERIFY(terminal.waitForStarted());
        const auto konsoleWindow=[&] {
            for(const auto &value:manager.snapshot().value("windows").toList())
                if(!value.toMap().value("title").toString().startsWith("Native Probe"))return value.toMap();
            return QVariantMap{};
        };
        QVERIFY2(QTest::qWaitFor([&]{return !konsoleWindow().isEmpty();},15000),"Konsole did not map");
        const auto terminalId=konsoleWindow().value("id").toULongLong();
        const auto probeId=first(manager,"Native Probe ClipT").value("id").toULongLong();
        const auto item=[&](quint64 id){return qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(),"client-"+QString::number(id)));};
        const auto focus=[&](quint64 id){manager.activate(id);
            return QTest::qWaitFor([&]{return item(id) && item(id)->hasActiveFocus();},3000);};
        const auto key=[&](Qt::Key key,Qt::KeyboardModifiers modifiers,uint code,const QString &text={}) {
            nativeKeyEvent(&scene.view,QEvent::KeyPress,key,modifiers,code,text);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,key,modifiers,code,text);
        };
        const auto control=[&](Qt::Key letter,uint code) {
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier,29);
            key(letter,Qt::ControlModifier,code);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,Qt::NoModifier,29);
        };
        const auto clipboard=[&] {
            // Reading needs the compositor to service the transfer: never block on it.
            QDBusPendingReply<QString> reply=api.asyncCall("Clipboard");
            if(!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        WireTrace wire(scene.compositor);
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            capture(scene.view,"native-terminal-clipboard-failure.png");
            qInfo()<<"Terminal clipboard failure state"<<manager.snapshot();
            wire.print();}});
        // Into the terminal: copied by a Qt application, pasted with Command-V.
        QVERIFY(focus(probeId));
        api.call("SetClipboard",QString("platinum terminal paste"));
        QTest::qWait(150);
        QVERIFY(focus(terminalId));
        QTest::qWait(600); // Konsole starts the program after mapping.
        wire.mark("command-v");
        commandKey(&scene.view,Qt::Key_V,47);
        QTest::qWait(150);
        key(Qt::Key_Return,{},28,"\r");
        QTRY_COMPARE_WITH_TIMEOUT(bytes(pasted),QByteArray("platinum terminal paste"),5000);
        // Out of the terminal: select its text with the mouse (Konsole has no
        // Select All shortcut), then Command-C copies it.
        LineProcess driver;
        driver.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        driver.process.start(QCoreApplication::applicationDirPath()+"/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        const auto pointTo=[&](QPointF surface) {
            const auto point=item(terminalId)->mapToScene(item(terminalId)->mapFromSurface(surface));
            return driver.send(QString("abs %1 %2 %3 %4").arg(qRound(point.x())).arg(qRound(point.y()))
                .arg(scene.view.width()).arg(scene.view.height()),"ok");
        };
        const auto size=item(terminalId)->surface()->destinationSize();
        wire.mark("drag-select command-c");
        QVERIFY(pointTo({4,qreal(size.height())-12}));
        QTest::qWait(50);
        QVERIFY(driver.send("button 272 1","ok"));
        for(int step=1;step<=8;++step) {
            QVERIFY(pointTo({4+(size.width()-40)*step/8.0,qreal(size.height())-12-(size.height()-110)*step/8.0}));
            QTest::qWait(30);
        }
        QVERIFY(pointTo({4,2})); // Past the top line: the selection clamps to it.
        QTest::qWait(50);
        QVERIFY(driver.send("button 272 0","ok"));
        QTest::qWait(150);
        commandKey(&scene.view,Qt::Key_C,46);
        QTest::qWait(150);
        QVERIFY(focus(probeId));
        QTRY_VERIFY2_WITH_TIMEOUT(clipboard().contains("PLATINUMMARKER ready"),
            qPrintable("Terminal text was not copied: "+clipboard()),5000);
        // Control-C is still the terminal's interrupt, not Copy.
        QVERIFY(focus(terminalId));
        wire.mark("control-c");
        control(Qt::Key_C,46);
        QTRY_COMPARE_WITH_TIMEOUT(bytes(interrupted),QByteArray("interrupted"),5000);
        QVERIFY(clipboard().contains("PLATINUMMARKER ready"));
        QVERIFY(capture(scene.view,"clipboard-terminal.png"));
        api.call("Finish");
        manager.closeWindow(terminalId);
        QTRY_COMPARE_WITH_TIMEOUT(terminal.state(),QProcess::NotRunning,10000);
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void commandChordDoesNotConsumeTypingAfterFocusChanges()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QProcess source, target;
        const auto cleanup = qScopeGuard([&] {
            for (auto *process : {&source, &target})
                if (process->state() != QProcess::NotRunning) {
                    process->kill();
                    process->waitForFinished(3000);
                }
        });
        for (auto [process, name] : {std::pair{&source, "HeldA"}, std::pair{&target, "HeldB"}}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath() + "/native-probe", {name});
            QVERIFY(process->waitForStarted());
        }
        QTRY_VERIFY(!first(manager, "Native Probe HeldA").isEmpty());
        QTRY_VERIFY(!first(manager, "Native Probe HeldB").isEmpty());
        const auto focus = [&](const QString &title) {
            const auto id = first(manager, title).value("id").toULongLong();
            QQuickItem *item = nullptr;
            if (!QTest::qWaitFor([&] {
                    item = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
                    return item != nullptr;
                }, 3000))
                return false;
            manager.activate(id);
            return QTest::qWaitFor([&] { return item && item->hasActiveFocus(); }, 3000);
        };
        QDBusInterface a("org.frankenstein.NativeProbeHeldA", "/Probe", "org.frankenstein.NativeProbe");
        QDBusInterface b("org.frankenstein.NativeProbeHeldB", "/Probe", "org.frankenstein.NativeProbe");
        QVERIFY(a.isValid() && b.isValid());
        QVERIFY(focus("Native Probe HeldA"));
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(a), 3000);
        // A dialog or another application can take focus before the chord's key-up.
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Meta, Qt::MetaModifier, 125);
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_C, Qt::MetaModifier, 46);
        QVERIFY(focus("Native Probe HeldB"));
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(b), 3000);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_C, Qt::MetaModifier, 46);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Meta, Qt::NoModifier, 125);
        QVERIFY(focus("Native Probe HeldA"));
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(a), 3000);
        QVERIFY(typeAscii(&scene.view, "ccc"));
        const auto text = [&] {
            QDBusPendingReply<QString> reply = a.asyncCall("Text");
            if (!QTest::qWaitFor([&] { return reply.isFinished(); }, 2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        const auto recordInput = qScopeGuard([&] {
            qInfo() << "Held-chord owned client at completion" << QDBusReply<QString>(a.call("InputState")).value();
        });
        QTRY_COMPARE(text(), QString("ccc"));
        a.call("Finish");
        b.call("Finish");
        QTRY_COMPARE(source.state(), QProcess::NotRunning);
        QTRY_COMPARE(target.state(), QProcess::NotRunning);
    }
    void aNewApplicationCopySupersedesADeferredShellCopy()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QProcess source, noClipboard;
        const auto cleanup = qScopeGuard([&] {
            for (auto *process : {&source, &noClipboard})
                if (process->state() != QProcess::NotRunning) {
                    process->kill(); process->waitForFinished(3000);
                }
        });
        source.setProcessEnvironment(scene.childEnvironment());
        source.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Pending"});
        QTRY_VERIFY(!first(manager, "Native Probe Pending").isEmpty());
        noClipboard.setProcessEnvironment(scene.childEnvironment());
        noClipboard.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QTRY_VERIFY(!first(manager, "Pointer Probe").isEmpty());
        const auto pointerId = first(manager, "Pointer Probe").value("id").toULongLong();
        manager.activate(pointerId);
        auto *pointerItem = visualItem(scene.view.contentItem(), "client-" + QString::number(pointerId));
        QTRY_VERIFY(pointerItem && pointerItem->hasActiveFocus());
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard && clipboard->active());
        // The raw pointer fixture never binds wl_data_device: this copy must wait.
        clipboard->copyText("older shell copy");
        QTest::qWait(100);
        QDBusInterface api("org.frankenstein.NativeProbePending", "/Probe", "org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        api.call("SetClipboard", QString("newer application copy"));
        QTRY_COMPARE(clipboard->text(), QString("newer application copy"));
        const auto sourceId = first(manager, "Native Probe Pending").value("id").toULongLong();
        manager.activate(sourceId);
        auto *sourceItem = visualItem(scene.view.contentItem(), "client-" + QString::number(sourceId));
        QTRY_VERIFY(sourceItem && sourceItem->hasActiveFocus());
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api), 3000);
        commandKey(&scene.view, Qt::Key_V, 47);
        const auto text = [&] {
            QDBusPendingReply<QString> reply = api.asyncCall("Text");
            if (!QTest::qWaitFor([&] { return reply.isFinished(); }, 2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        QTRY_COMPARE(text(), QString("newer application copy"));
        api.call("Finish");
        QTRY_COMPARE(source.state(), QProcess::NotRunning);
    }
    void clipboardPreviewBoundsImagesWithoutChangingTheCopiedData()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto *clipboard = qobject_cast<Clipboard *>(scene.manager->clipboard());
        QVERIFY(clipboard && clipboard->active());
        const auto png = [](int side) {
            QImage image(side, side, QImage::Format_RGB32);
            image.fill(Qt::blue);
            QByteArray result;
            QBuffer buffer(&result);
            if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
                return QByteArray();
            return result;
        };
        QMimeData picture;
        const auto small = png(32);
        QVERIFY(!small.isEmpty());
        picture.setData("image/png", small);
        scene.compositor.selectionRetained(&picture);
        QCOMPARE(clipboard->kind(), QString("picture"));
        QVERIFY(clipboard->picture().toString().startsWith("data:image/png;base64,"));
        const auto preview = QByteArray::fromBase64(clipboard->picture().toString().section(',', 1).toLatin1());
        QCOMPARE(QImage::fromData(preview).size(), QSize(32, 32));
        // 4097² RGB pixels exceed the preview budget, despite a tiny PNG encoding.
        const auto large = png(4097);
        QVERIFY(!large.isEmpty() && large.size() < 32 * 1024 * 1024);
        picture.setData("image/png", large);
        picture.setData("text/plain;charset=utf-8", "large image description");
        scene.compositor.selectionRetained(&picture);
        QCOMPARE(clipboard->kind(), QString("text"));
        QCOMPARE(clipboard->text(), QString("large image description"));
        QCOMPARE(picture.data("image/png"), large); // No truncation of actual paste data.
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->data("image/png"), large);
        QMimeData text;
        text.setData("text/plain;charset=utf-8", QByteArray(300 * 1024, 'x'));
        scene.compositor.selectionRetained(&text);
        QCOMPARE(clipboard->text().size(), 256 * 1024);
    }
    void clipboardOutlivesTheApplicationThatCopied()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess source,target;
        const auto cleanup=qScopeGuard([&]{for(auto *process:{&source,&target})
            if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(3000);}});
        for(auto [process,name]:{std::pair{&source,"ClipA"},std::pair{&target,"ClipB"}}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            QVERIFY(process->waitForStarted());
        }
        QTRY_VERIFY(!first(manager,"Native Probe ClipA").isEmpty());
        QTRY_VERIFY(!first(manager,"Native Probe ClipB").isEmpty());
        QDBusInterface a("org.frankenstein.NativeProbeClipA","/Probe","org.frankenstein.NativeProbe");
        QDBusInterface b("org.frankenstein.NativeProbeClipB","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(a.isValid() && b.isValid());
        const auto focus=[&](const QString &title){const auto id=first(manager,title).value("id").toULongLong();
            manager.activate(id);
            auto *item=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            return QTest::qWaitFor([&]{return item && item->hasActiveFocus();},3000);};
        const auto text=[&] {
            QDBusPendingReply<QString> reply=b.asyncCall("Text");
            if(!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        QVERIFY(focus("Native Probe ClipA"));
        a.call("SetClipboard",QString::fromUtf8("Kept after Quit ✓"));
        QTest::qWait(300); // The compositor keeps its own copy as soon as it is offered.
        a.call("Finish");
        QTRY_COMPARE(source.state(),QProcess::NotRunning);
        QTRY_VERIFY(first(manager,"Native Probe ClipA").isEmpty());
        QVERIFY(focus("Native Probe ClipB"));
        // The probe's own window activation must arrive before the paste keystroke.
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(b),3000);
        commandKey(&scene.view,Qt::Key_V,47);
        QTRY_COMPARE(text(),QString::fromUtf8("Kept after Quit ✓"));
        b.call("Finish");
        QTRY_COMPARE(target.state(),QProcess::NotRunning);
    }
    // Recent Clippings (Lily Hewitt, 2026-11-12: "copy multiple things and be able to switch between them"):
    // each copy joins the history once, newest first; a password manager's secret copy never does;
    // choosing an older clipping makes it what the next paste gets, from the strip's menu as well.
    void recentClippingsSwitchWhatThePasteGets()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        auto *clipboard=qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard);
        QProcess source,target;
        const auto cleanup=qScopeGuard([&]{for(auto *process:{&source,&target})
            if(process->state()!=QProcess::NotRunning){process->kill();process->waitForFinished(3000);}});
        for(auto [process,name]:{std::pair{&source,"HistA"},std::pair{&target,"HistB"}}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            QVERIFY(process->waitForStarted());
        }
        QTRY_VERIFY(!first(manager,"Native Probe HistA").isEmpty());
        QTRY_VERIFY(!first(manager,"Native Probe HistB").isEmpty());
        QDBusInterface a("org.frankenstein.NativeProbeHistA","/Probe","org.frankenstein.NativeProbe");
        QDBusInterface b("org.frankenstein.NativeProbeHistB","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(a.isValid() && b.isValid());
        const auto focus=[&](const QString &title){const auto id=first(manager,title).value("id").toULongLong();
            manager.activate(id);
            auto *item=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            return QTest::qWaitFor([&]{return item && item->hasActiveFocus();},3000);};
        // Never a blocking call into a probe that may be pasting: it waits on this compositor.
        const auto text=[&](QDBusInterface &probe){
            QDBusPendingReply<QString> reply=probe.asyncCall("Text");
            if(!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();};
        const auto labels=[&]{QStringList result;for(const auto &c:clipboard->history())result<<c.toMap().value("label").toString();return result;};
        const auto current=[&]{for(const auto &c:clipboard->history())if(c.toMap().value("current").toBool())return c.toMap().value("label").toString();return QString();};
        QVERIFY(focus("Native Probe HistA"));
        for(const auto *copy:{"First clipping","Second clipping","First clipping","Third clipping"}) {
            a.call("SetClipboard",QString::fromUtf8(copy));
            QTRY_COMPARE(current(),QString::fromUtf8(copy));
        }
        // Copied again, "First" moved up instead of repeating.
        QCOMPARE(labels(),(QStringList{"Third clipping","First clipping","Second clipping"}));
        a.call("SetSecretClipboard",QString("hunter2"));
        QTRY_VERIFY(current().isEmpty()); // The clipboard holds the secret, which no clipping shows.
        QTest::qWait(300);
        QCOMPARE(labels(),(QStringList{"Third clipping","First clipping","Second clipping"}));
        // From the strip's menu: the clippings, the clipboard's own checked, then its commands.
        const auto entries=[&]{QVariant result;QMetaObject::invokeMethod(scene.view.rootObject(),"stripMenuEntries",
            Q_RETURN_ARG(QVariant,result),Q_ARG(QVariant,QString("clipboard")));return result.toList();};
        QCOMPARE(entries().size(),6);
        QCOMPARE(entries().at(2).toMap().value("text").toString(),QString("Second clipping"));
        QCOMPARE(entries().at(4).toMap().value("text").toString(),QString("Show Clipboard"));
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(),"dispatchShellCommand",
            Q_ARG(QVariant,QVariant("clipping")),Q_ARG(QVariant,QVariant(2))));
        QTRY_COMPARE(current(),QString("Second clipping"));
        QCOMPARE(labels().first(),QString("Second clipping"));
        QVERIFY(entries().at(0).toMap().value("checked").toBool());
        // The next paste gets it: here, in the application that has the keyboard.
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(a),3000);
        commandKey(&scene.view,Qt::Key_V,47);
        QTRY_COMPARE(text(a),QString("Second clipping"));
        // The application that copied them quits; the clippings stay.
        a.call("Finish");
        QTRY_COMPARE(source.state(),QProcess::NotRunning);
        QTRY_VERIFY(first(manager,"Native Probe HistA").isEmpty());
        QCOMPARE(labels(),(QStringList{"Second clipping","Third clipping","First clipping"}));
        // The Clipboard window lists them too; clicking one switches the clipboard.
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(),"dispatchShellCommand",
            Q_ARG(QVariant,QVariant("show-clipboard")),Q_ARG(QVariant,QVariant(0))));
        QQuickItem *row=nullptr;
        QTRY_VERIFY((row=visualItem(scene.view.contentItem(),"clipboard-history-2")) && row->isVisible());
        QVERIFY(capture(scene.view,"native-clipboard-history.png"));
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},row->mapToScene(QPointF(row->width()/2,row->height()/2)).toPoint());
        QTRY_COMPARE(current(),QString("First clipping"));
        QTRY_COMPARE(visualItem(scene.view.contentItem(),"clipboard-text")->property("text").toString(),QString("First clipping"));
        // Pasted in another application, given the keyboard after the switch (the window closed first).
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Escape,{},1);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Escape,{},1);
        QTRY_VERIFY(!visualItem(scene.view.contentItem(),"clipboard-history-2") || !visualItem(scene.view.contentItem(),"clipboard-history-2")->isVisible());
        // Closing the window gives the keyboard straight back to the application in front, so
        // Command-V goes to it, not to the desktop.
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(b),3000);
        commandKey(&scene.view,Qt::Key_V,47);
        QTRY_COMPARE(text(b),QString("First clipping"));
        // Clear Clipboard History keeps only the clipboard itself.
        clipboard->clearHistory();
        QCOMPARE(labels(),(QStringList{"First clipping"}));
        b.call("Finish");
    }
    void shellTextFieldsShareTheClipboardWithApplications()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath()+"/native-probe",{"ClipS"});
        const auto stop=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        QTRY_VERIFY(!first(manager,"Native Probe ClipS").isEmpty());
        const auto id=first(manager,"Native Probe ClipS").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QDBusInterface api("org.frankenstein.NativeProbeClipS","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        const auto text=[&] {
            QDBusPendingReply<QString> reply=api.asyncCall("Text");
            if(!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        auto *browser=scene.view.rootObject()->findChild<QObject *>("application-browser");
        QVERIFY(browser);
        // An application's copy pastes into the shell's search field with Command-V.
        api.call("SetClipboard",QString("platinum"));
        QTest::qWait(300);
        altKey(&scene.view,Qt::Key_D,32);
        QTRY_VERIFY(browser->property("opened").toBool());
        auto *search=visualItem(scene.view.contentItem(),"application-search");
        QVERIFY(search);
        QTRY_VERIFY(search->hasActiveFocus());
        commandKey(&scene.view,Qt::Key_V,47);
        QTRY_COMPARE(search->property("text").toString(),QString("platinum"));
        // The shell's copy pastes into the application.
        commandKey(&scene.view,Qt::Key_A,30);
        QVERIFY(typeAscii(&scene.view,"dreams"));
        commandKey(&scene.view,Qt::Key_A,30);
        commandKey(&scene.view,Qt::Key_C,46);
        QTest::qWait(150);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Escape,{},1);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Escape,{},1);
        QTRY_VERIFY(!browser->property("opened").toBool());
        QTRY_VERIFY(client->hasActiveFocus());
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api),3000);
        commandKey(&scene.view,Qt::Key_V,47);
        QTRY_COMPARE(text(),QString("dreams"));
        api.call("Finish");
        QTRY_COMPARE(app.state(),QProcess::NotRunning);
    }
    void commandLineCopiesReachTheShellSearchField()
    {
        QGuiApplication::clipboard()->clear();
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard && clipboard->active());
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"ToolShell"});
        const auto cleanup = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe ToolShell").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeToolShell", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(api));
        // Establish both a Qt data device and a previous shell-visible copy.
        api.call("SetClipboard", QString("previous-application-copy"));
        QTRY_COMPARE(clipboard->text(), QString("previous-application-copy"));
        OwnedProcess tool;
        QVERIFY(tool.start(QCoreApplication::applicationDirPath() + "/data-control-probe", scene.childEnvironment()));
        QVERIFY(!tool.next("ready").isEmpty());
        QVERIFY(tool.send("copy 0 command-line-copy"));
        QVERIFY(!tool.next("send 0").isEmpty());
        QVERIFY(tool.send("finish 0"));
        QVERIFY(!tool.next("finished 0 ").isEmpty());
        QTRY_COMPARE(clipboard->text(), QString("command-line-copy"));
        auto *browser = scene.view.rootObject()->findChild<QObject *>("application-browser");
        QVERIFY(browser);
        altKey(&scene.view, Qt::Key_D, 32);
        QTRY_VERIFY(browser->property("opened").toBool());
        auto *search = visualItem(scene.view.contentItem(), "application-search");
        QVERIFY(search);
        QTRY_VERIFY(search->hasActiveFocus());
        commandKey(&scene.view, Qt::Key_V, 47);
        QTRY_COMPARE(search->property("text").toString(), QString("command-line-copy"));
        api.call("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
    }
    void desktopCopyPutsSelectedIconNamesOnTheClipboard()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        auto *items=qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(items);
        for(const auto *name:{"Platinum Notes.txt","Dreams.txt"}) {
            QFile file(items->directory()+"/"+name);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        items->refresh();
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath()+"/native-probe",{"ClipD"});
        const auto stop=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        QTRY_VERIFY(!first(manager,"Native Probe ClipD").isEmpty());
        const auto id=first(manager,"Native Probe ClipD").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        QVERIFY(client);
        QDBusInterface api("org.frankenstein.NativeProbeClipD","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        QVERIFY(manager.activateDesktop());
        QTRY_VERIFY(manager.desktopActive());
        items->clearSelection();
        for(int row=0;row<items->rowCount();++row) {
            const auto name=items->data(items->index(row),DesktopItems::NameRole).toString();
            if(name.endsWith(".txt"))items->select(items->data(items->index(row),DesktopItems::KeyRole).toString(),true);
        }
        QCOMPARE(items->selectionCount(),2);
        const auto expected=items->selectedNames();
        QVERIFY(expected.contains("Platinum Notes.txt") && expected.contains("Dreams.txt") && expected.contains('\n'));
        // Command-C on the desktop copies the names, as the 9.2.2 Finder does.
        commandKey(&scene.view,Qt::Key_C,46);
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        // The probe's own window activation must arrive before the paste keystroke.
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api),3000);
        commandKey(&scene.view,Qt::Key_V,47);
        const auto text=[&] {
            QDBusPendingReply<QString> reply=api.asyncCall("Text");
            if(!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        QTRY_COMPARE(text(),expected);
        api.call("Finish");
        QTRY_COMPARE(app.state(),QProcess::NotRunning);
    }
    void shellAccessoryOutlineDefersMovementAndCancelsCleanly()
    {
        NativeScene scene; QVERIFY(scene.show());
        auto &manager=*scene.manager;
        auto *root=scene.view.rootObject();
        QVERIFY(QMetaObject::invokeMethod(root,"dispatchShellCommand",
            Q_ARG(QVariant,QVariant("about")),Q_ARG(QVariant,QVariant(0))));
        auto *window=visualItem(scene.view.contentItem(),"about-computer-window"); QVERIFY(window);
        QTRY_VERIFY(window->isVisible() && window->hasActiveFocus());
        const auto origin=window->position();
        const auto title=window->mapToScene(QPointF(60,12)).toPoint();
        QTest::mousePress(&scene.view,Qt::LeftButton,{},title);
        QTRY_VERIFY(manager.windowMoveActive());
        QTest::mouseMove(&scene.view,title+QPoint(50,30),30);
        QCOMPARE(window->position(),origin);
        QCOMPARE(manager.windowMoveRect().topLeft(),origin.toPoint()+QPoint(50,30));
        QVERIFY(capture(scene.view,"shell-accessory-outline-preview.png"));
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},title+QPoint(50,30));
        QTRY_VERIFY(!manager.windowMoveActive());
        QCOMPARE(window->position(),origin+QPointF(50,30));
        const auto committed=window->position();
        const auto second=window->mapToScene(QPointF(60,12)).toPoint();
        QTest::mousePress(&scene.view,Qt::LeftButton,{},second);
        QTest::mouseMove(&scene.view,second+QPoint(30,20),30);
        QTRY_VERIFY(manager.windowMoveActive());
        QTest::keyClick(&scene.view,Qt::Key_Escape);
        QTRY_VERIFY(!manager.windowMoveActive());
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},second+QPoint(30,20));
        QCOMPARE(window->position(),committed);
        QVERIFY(window->isVisible());
    }
    void fileMenuPreservesProvidersAndFallbackClosesTheActualWindow_data()
    {
        QTest::addColumn<bool>("shortcut");QTest::newRow("menu")<<false;QTest::newRow("command-w")<<true;
    }
    void fileMenuPreservesProvidersAndFallbackClosesTheActualWindow()
    {
        QFETCH(bool,shortcut);
        NativeScene scene;QVERIFY(scene.show());auto &manager=*scene.manager;
        QProcess probe;probe.setProcessEnvironment(scene.childEnvironment());
        const auto stop=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"FileFallback"});
        QVERIFY(probe.waitForStarted());QTRY_VERIFY(!first(manager,"Native Probe FileFallback").isEmpty());
        auto *broker=qobject_cast<MenuBroker*>(manager.menuBroker());QVERIFY(broker);
        QTRY_VERIFY(!broker->menus().isEmpty() && !broker->busy());
        auto *root=scene.view.rootObject();
        const auto expectedWindow=manager.activeWindowId();QVERIFY(expectedWindow);
        manager.closeActiveWindow(expectedWindow+1000);QTest::qWait(30);
        QCOMPARE(probe.state(),QProcess::Running); // Stale menu target cannot close a different active window.
        const auto roots=[&]{return root->property("barEntries").toList();};
        QTRY_COMPARE(roots().at(1).toMap().value("kind").toString(),QString("export"));
        const auto providerId=roots().at(1).toMap().value("id");
        QDBusInterface api("org.frankenstein.NativeProbeFileFallback","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        QDBusPendingCallWatcher renameCall(api.asyncCall("RenameFileMenu", QString("Actions")));
        QTRY_VERIFY(renameCall.isFinished());
        const QDBusReply<QString> renamed = renameCall.reply();
        QVERIFY2(renamed.isValid(), qPrintable(renamed.error().message()));
        QCOMPARE(renamed.value(), QString("Actions"));
        // Separate exporter/broker propagation from QML File-root classification.
        QTRY_COMPARE(broker->menus().first().toMap().value("label").toString(), QString("Actions"));
        QTRY_COMPARE(roots().at(1).toMap().value("kind").toString(),QString("app-file"));
        QCOMPARE(roots().at(2).toMap().value("id"),providerId);
        QCOMPARE(roots().at(2).toMap().value("label").toString(),QString("Actions"));
        auto *file=visualItem(scene.view.contentItem(),"bar-entry-1");QVERIFY(file);
        file->parentItem()->ensurePolished();
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},file->mapToScene({file->width()/2,8}).toPoint());
        QTRY_VERIFY(manager.menuOpen());
        auto *close=visualItem(scene.view.contentItem(),"desktop-command-file-close-window");
        QTRY_VERIFY(close && close->isVisible() && close->isEnabled());
        QVERIFY(capture(scene.view,"file-menu-real-close-fallback.png"));
        if(shortcut){
            QTest::keyClick(&scene.view,Qt::Key_Escape);QTRY_VERIFY(!manager.menuOpen());
            QTRY_VERIFY(manager.canCloseActiveWindow());
            QCOMPARE(manager.activeWindowId(), expectedWindow);
            QVERIFY(!manager.desktopActive());
            // Close Window's key from the shortcut table (MenuShortcuts), as the File menu shows it. Its
            // Shortcut sits in a Repeater's item, which is the desktop's visual child, not its QObject one.
            QObject *binding = nullptr;
            std::function<void(QQuickItem *)> look = [&](QQuickItem *item)
            {
                if (!binding)
                    binding = item->findChild<QObject *>("menu-shortcut-file.close-window", Qt::FindDirectChildrenOnly);
                for (auto *child : item->childItems())
                    look(child);
            };
            look(scene.view.contentItem());
            QVERIFY(binding);
            QTRY_VERIFY(binding->property("enabled").toBool());
            // Use the same hardware-shaped Meta chord as the other native shortcut
            // tests: the compositor's XKB state needs real modifier scan codes.
            commandKey(&scene.view,Qt::Key_W,17);
        } else QTest::mouseClick(&scene.view,Qt::LeftButton,{},close->mapToScene({close->width()/2,8}).toPoint());
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
        QTRY_VERIFY(!manager.canCloseActiveWindow());
    }
    void shellMenusCloseOnAKeyLikeMacOS9()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        int deliveredKeys = 0;
        auto *logger = wl_display_add_protocol_logger(scene.compositor.display(),
            [](void *data, wl_protocol_logger_type direction, const wl_protocol_logger_message *message) {
                if (direction == WL_PROTOCOL_LOGGER_EVENT &&
                    QByteArrayView(wl_resource_get_class(message->resource)) == "wl_keyboard" &&
                    QByteArrayView(message->message->name) == "key")
                    ++*static_cast<int *>(data);
            }, &deliveredKeys);
        QVERIFY(logger);
        const auto releaseLogger = qScopeGuard([&] { wl_protocol_logger_destroy(logger); });
        auto &manager=*scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath()+"/native-probe",{"MenuKeys"});
        const auto stop=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        QTRY_VERIFY(!first(manager,"Native Probe MenuKeys").isEmpty());
        const auto id=first(manager,"Native Probe MenuKeys").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        QTRY_VERIFY(client && client->hasActiveFocus());
        QDBusInterface api("org.frankenstein.NativeProbeMenuKeys","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api), 3000);
        auto *root=scene.view.rootObject();
        // The Apple menu is the desktop's own; a key closes it and reaches nothing else.
        auto *apple=visualItem(scene.view.contentItem(),"bar-entry-0");
        QVERIFY(apple);
        const auto at=apple->mapToScene(QPointF(apple->width()/2,apple->height()/2)).toPoint();
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},at);
        QTRY_COMPARE(root->property("openMenu").toInt(),0);
        QVERIFY(manager.menuOpen());
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Down,{},108);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Down,{},108);
        QTRY_COMPARE(root->property("openMenu").toInt(),-1);
        QTRY_VERIFY(!manager.menuOpen());
        // A modifier alone leaves it open.
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},at);
        QTRY_COMPARE(root->property("openMenu").toInt(),0);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Shift,Qt::ShiftModifier,42);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Shift,{},42);
        QTest::qWait(100);
        QCOMPARE(root->property("openMenu").toInt(),0);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Escape,{},1);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Escape,{},1);
        QTRY_COMPARE(root->property("openMenu").toInt(),-1);
        // Typing then reaches the application again; the closing key did not.
        QTRY_VERIFY(client->hasActiveFocus());
        const auto inputState = [&] {
            return QVariantMap{{"itemFocus", client->hasActiveFocus()},
                               {"inputEnabled", client->property("inputEventsEnabled")},
                               {"seatFocus", scene.compositor.defaultSeat()->keyboardFocus() ==
                                   qobject_cast<QWaylandQuickItem *>(client)->surface()},
                               {"menuOpen", manager.menuOpen()},
                               {"shellMenuOpen", manager.property("shellMenuOpen")},
                               {"hostActive", scene.view.isActive()}};
        };
        qInfo() << "Menu-key input state before typing" << inputState();
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api), 3000);
        const auto beforeKeys = deliveredKeys;
        QVERIFY(typeAscii(&scene.view,"ok"));
        qInfo() << "Menu-key input state after typing" << inputState()
                << "forwarded keyboard events" << deliveredKeys - beforeKeys;
        const auto recordInput = qScopeGuard([&] {
            qInfo() << "Menu-key owned client at completion" << QDBusReply<QString>(api.call("InputState")).value();
        });
        QDBusPendingReply<QString> reply=api.asyncCall("Text");
        QVERIFY(QTest::qWaitFor([&]{return reply.isFinished();},2000));
        QTRY_COMPARE(QDBusReply<QString>(api.call("Text")).value(),QString("ok"));
        api.call("Finish");
        QTRY_COMPARE(app.state(),QProcess::NotRunning);
    }
    void commandTabCyclesApplicationsByNameLikeMacOS9()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess first_,second;
        const auto stop=qScopeGuard([&]{for(auto *p:{&first_,&second})if(p->state()!=QProcess::NotRunning){p->kill();p->waitForFinished(3000);}});
        // Started in reverse name order, so stacking order and name order differ.
        for(auto [process,name]:{std::pair{&second,"Zulu"},std::pair{&first_,"Alpha"}}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            QVERIFY(process->waitForStarted());
            QTRY_VERIFY(!first(manager,QString("Native Probe ")+name).isEmpty());
        }
        const auto active=[&]{return manager.snapshot().value("activeApplication").toString();};
        const auto names=[&]{QStringList out;
            QVariant result;
            QMetaObject::invokeMethod(scene.view.rootObject(),"applicationsByName",Q_RETURN_ARG(QVariant,result));
            for(const auto &app:result.toList())out<<app.toMap().value("name").toString();
            return out;};
        // The Application menu's list is by name.
        const auto list=names();
        QCOMPARE(list.size(),3);
        QStringList sorted=list;
        std::sort(sorted.begin(),sorted.end(),[](const QString &a,const QString &b){return a.compare(b,Qt::CaseInsensitive)<0;});
        QCOMPARE(list,sorted);
        QVERIFY(list.contains("Finder"));
        const auto tab=[&](bool back) {
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Meta,Qt::MetaModifier,125);
            if(back)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Shift,Qt::MetaModifier|Qt::ShiftModifier,42);
            const auto key=back?Qt::Key_Backtab:Qt::Key_Tab;
            const auto modifiers=back?Qt::MetaModifier|Qt::ShiftModifier:Qt::MetaModifier;
            nativeKeyEvent(&scene.view,QEvent::KeyPress,key,modifiers,15);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,key,modifiers,15);
            if(back)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Shift,Qt::MetaModifier,42);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Meta,Qt::NoModifier,125);
        };
        // Each press brings the next application in that list forward, wrapping.
        auto at=list.indexOf(active());
        QVERIFY(at>=0);
        for(int step=1;step<=4;++step) {
            tab(false);
            QTRY_COMPARE(active(),list.at((at+step)%3));
        }
        at=(at+4)%3;
        tab(true);
        QTRY_COMPARE(active(),list.at((at+2)%3));
        QVERIFY(capture(scene.view,"command-tab.png"));
    }
    // Workspaces, as in Sway/i3 (Lily Hewitt, 2026-11-12): Command-1…9 show one, Command-Control-1…9
    // move the front window there, Alt-Tab visits the ones with windows, Command-Tab is unchanged.
    void workspacesHideWindowsAndAltTabVisitsOnesInUse()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess alpha,zulu;
        const auto stop=qScopeGuard([&]{for(auto *p:{&alpha,&zulu})if(p->state()!=QProcess::NotRunning){p->kill();p->waitForFinished(3000);}});
        for(auto [process,name]:{std::pair{&alpha,"Alpha"},std::pair{&zulu,"Zulu"}}) {
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            QVERIFY(process->waitForStarted());
            QTRY_VERIFY(!first(manager,QString("Native Probe ")+name).isEmpty());
        }
        const auto window=[&](const char *name){return first(manager,QString("Native Probe ")+name);};
        const auto shown=[&]{return manager.snapshot().value("shownWorkspace").toInt();};
        const auto active=[&]{return manager.snapshot().value("activeApplication").toString();};
        const auto press=[&](Qt::Key key,Qt::KeyboardModifiers modifiers,quint32 code) {
            if(modifiers&Qt::MetaModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Meta,Qt::MetaModifier,125);
            if(modifiers&Qt::AltModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Alt,Qt::AltModifier,56);
            if(modifiers&Qt::ControlModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,modifiers,29);
            if(modifiers&Qt::ShiftModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Shift,modifiers,42);
            nativeKeyEvent(&scene.view,QEvent::KeyPress,key,modifiers,code);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,key,modifiers,code);
            if(modifiers&Qt::ShiftModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Shift,modifiers&~Qt::ShiftModifier,42);
            if(modifiers&Qt::ControlModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,modifiers&~(Qt::ControlModifier|Qt::ShiftModifier),29);
            if(modifiers&Qt::AltModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Alt,Qt::NoModifier,56);
            if(modifiers&Qt::MetaModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Meta,Qt::NoModifier,125);
        };
        QCOMPARE(shown(),1);
        QCOMPARE(window("Alpha").value("workspace").toInt(),1);
        manager.activate(window("Alpha").value("id").toULongLong());
        QTRY_VERIFY(window("Alpha").value("active").toBool());
        const auto alphaName=active();
        manager.activate(window("Zulu").value("id").toULongLong());
        QTRY_VERIFY(window("Zulu").value("active").toBool());
        const auto zuluName=active();
        QVERIFY(alphaName!=zuluName);
        // Zulu is in front: Command-Control-3 sends it to workspace 3, and Alpha comes forward.
        press(Qt::Key_3,Qt::MetaModifier|Qt::ControlModifier,4);
        QTRY_COMPARE(window("Zulu").value("workspace").toInt(),3);
        QTRY_VERIFY(!window("Zulu").value("visible").toBool());
        QTRY_COMPARE(active(),alphaName);
        QCOMPARE(shown(),1); // Sway doesn't follow the window
        // An empty workspace is chosen by number; Alpha waits on 1.
        press(Qt::Key_5,Qt::MetaModifier,6);
        QTRY_COMPARE(shown(),5);
        QTRY_VERIFY(!window("Alpha").value("visible").toBool());
        QTRY_VERIFY(manager.snapshot().value("desktopActive").toBool());
        // Alt-Tab goes only to workspaces with windows: 5 → (nothing on 6-9) → 1 → 3 → 1.
        press(Qt::Key_Tab,Qt::AltModifier,15);
        QTRY_COMPARE(shown(),1);
        QTRY_VERIFY(window("Alpha").value("visible").toBool());
        QCOMPARE(active(),alphaName);
        press(Qt::Key_Tab,Qt::AltModifier,15);
        QTRY_COMPARE(shown(),3);
        QTRY_VERIFY(window("Zulu").value("visible").toBool());
        QTRY_VERIFY(!window("Alpha").value("visible").toBool());
        QTRY_COMPARE(active(),zuluName);
        press(Qt::Key_Backtab,Qt::AltModifier|Qt::ShiftModifier,15);
        QTRY_COMPARE(shown(),1);
        // The Control Strip's menu lists them, the one showing checked, with what is on each.
        QVariant entries;
        QMetaObject::invokeMethod(scene.view.rootObject(),"workspaceMenuEntries",Q_RETURN_ARG(QVariant,entries));
        const auto list=entries.toList();
        QCOMPARE(list.size(),9);
        QVERIFY(list.at(0).toMap().value("checked").toBool());
        QVERIFY(list.at(0).toMap().value("text").toString().contains(alphaName));
        QVERIFY(!list.at(2).toMap().value("checked").toBool());
        QCOMPARE(list.at(2).toMap().value("text").toString(),"Workspace 3 — "+zuluName);
        QCOMPARE(list.at(4).toMap().value("text").toString(),QString("Workspace 5"));
        // The Application menu and switcher say where windows wait (Lily Hewitt, 2026-11-14):
        // Zulu is only on 3, so it reads "Zulu (3)"; Alpha, showing on 1, reads "Alpha (1)" (2026-11-15).
        QVariant byName;
        QMetaObject::invokeMethod(scene.view.rootObject(),"applicationsByName",Q_RETURN_ARG(QVariant,byName));
        const auto label=[&](const QString &name){
            for(const auto &entry:byName.toList())
                if(entry.toMap().value("name").toString()==name)return entry.toMap().value("label").toString();
            return QString();};
        QCOMPARE(label(alphaName),alphaName+" (1)");
        QCOMPARE(label(zuluName),zuluName+" (3)");
        // Command-Tab still switches applications (Finder, Alpha, Zulu by name); reaching Zulu
        // shows the workspace its window is on.
        QTRY_COMPARE(active(),alphaName);
        for(int presses=0;presses<3 && active()!=zuluName;++presses) {
            const auto before=active();
            press(Qt::Key_Tab,Qt::MetaModifier,15);
            QTRY_VERIFY(active()!=before);
        }
        QCOMPARE(active(),zuluName);
        QTRY_COMPARE(shown(),3);
        QTRY_VERIFY(window("Zulu").value("visible").toBool());
        QVERIFY(!window("Alpha").value("visible").toBool());
        QVERIFY(capture(scene.view,"workspaces.png"));
    }
    // The desktop's own windows are on workspaces too (WorkspaceMember.qml).
    void deskAccessoriesWaitOnTheirWorkspace()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        auto *calculator=visualItem(scene.view.contentItem(),"calculator-window");
        QVERIFY(calculator);
        auto *member=calculator->property("workspaceMember").value<QObject *>();
        QVERIFY(member);
        const auto shown=[&]{return manager.snapshot().value("shownWorkspace").toInt();};
        const auto away=[&]{return member->property("away").toBool();};
        const auto press=[&](Qt::Key key,Qt::KeyboardModifiers modifiers,quint32 code) {
            if(modifiers&Qt::MetaModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Meta,Qt::MetaModifier,125);
            if(modifiers&Qt::AltModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Alt,modifiers,56);
            if(modifiers&Qt::ControlModifier)nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,modifiers,29);
            nativeKeyEvent(&scene.view,QEvent::KeyPress,key,modifiers,code);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,key,modifiers,code);
            if(modifiers&Qt::ControlModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,modifiers&~Qt::ControlModifier,29);
            if(modifiers&Qt::AltModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Alt,Qt::NoModifier,56);
            if(modifiers&Qt::MetaModifier)nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Meta,Qt::NoModifier,125);
        };
        QVERIFY(QMetaObject::invokeMethod(calculator,"open"));
        QTRY_VERIFY(calculator->isVisible() && calculator->hasActiveFocus());
        QCOMPARE(member->property("workspace").toInt(),1);
        // Opening it hands it the keyboard in a later turn of the event loop; let that settle.
        QTest::qWait(250);
        // Another workspace: the Calculator waits on 1, out of sight and out of the keyboard's way.
        press(Qt::Key_2,Qt::MetaModifier,3);
        QTRY_COMPARE(shown(),2);
        QTRY_VERIFY(away());
        QCOMPARE(calculator->opacity(),0.0);
        QVERIFY(!calculator->isEnabled());
        QVERIFY(calculator->isVisible()); // still open
        // Alt-Tab counts it: workspace 1 has a window.
        press(Qt::Key_Tab,Qt::AltModifier,15);
        QTRY_COMPARE(shown(),1);
        QTRY_VERIFY(!away());
        QCOMPARE(calculator->opacity(),1.0);
        // Command-Control-3 with the Calculator in front sends it to 3, and the menu says so.
        QVERIFY(QMetaObject::invokeMethod(calculator,"open"));
        QTRY_VERIFY(calculator->hasActiveFocus());
        press(Qt::Key_3,Qt::MetaModifier|Qt::ControlModifier,4);
        QTRY_COMPARE(member->property("workspace").toInt(),3);
        QTRY_VERIFY(away());
        QCOMPARE(shown(),1);
        QVariant entries;
        QMetaObject::invokeMethod(scene.view.rootObject(),"workspaceMenuEntries",Q_RETURN_ARG(QVariant,entries));
        QCOMPARE(entries.toList().at(2).toMap().value("text").toString(),QString("Workspace 3 — Calculator"));
        // An application window opens on workspace 3 too.
        press(Qt::Key_3,Qt::MetaModifier,4);
        QTRY_COMPARE(shown(),3);
        QProcess probe;
        const auto stop=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.setProcessEnvironment(scene.childEnvironment());
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Neighbour"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Neighbour").isEmpty());
        QTRY_COMPARE(first(manager,"Native Probe Neighbour").value("workspace").toInt(),3);
        manager.activate(first(manager,"Native Probe Neighbour").value("id").toULongLong());
        QTRY_VERIFY(first(manager,"Native Probe Neighbour").value("active").toBool());
        manager.showWorkspace(1);
        QTRY_COMPARE(shown(),1);
        QTRY_VERIFY(away());
        // Choosing the Calculator again (the Apple menu, Command-Tab) shows its workspace, with the
        // Calculator in front of the application window there.
        QVERIFY(QMetaObject::invokeMethod(calculator,"open"));
        QTRY_COMPARE(shown(),3);
        QTRY_VERIFY(!away());
        QTRY_VERIFY(calculator->hasActiveFocus());
        QTRY_VERIFY(manager.snapshot().value("desktopActive").toBool());
        QVERIFY(first(manager,"Native Probe Neighbour").value("visible").toBool());
        // Closed and opened again, it joins the workspace showing now.
        QVERIFY(QMetaObject::invokeMethod(calculator,"close"));
        press(Qt::Key_5,Qt::MetaModifier,6);
        QTRY_COMPARE(shown(),5);
        QVERIFY(QMetaObject::invokeMethod(calculator,"open"));
        QTRY_COMPARE(member->property("workspace").toInt(),5);
        QVERIFY(!away());
    }
    // Restart Desktop (Lily Hewitt, 2026-11-12): applications close as at Log Out, the desktop ends
    // with RestartDesktopExit, and the next desktop opens them again, with the desk accessories.
    void restartDesktopClosesApplicationsAndReopensThem()
    {
        qputenv("PLATINUM_DESKTOP_RESTART", "75"); // as the session supervisor sets it
        const auto unset=qScopeGuard([]{qunsetenv("PLATINUM_DESKTOP_RESTART");});
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QVERIFY(QDir().mkpath(scene.files.path()+"/applications"));
        QFile entry(scene.files.path()+"/applications/org.frankenstein.NativeProbeReopen.desktop");
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Desktop Entry]\nType=Application\nName=Reopen Probe\nExec="+
                    ("\""+QCoreApplication::applicationDirPath()+"/native-probe\" Reopen").toUtf8()+"\n");
        entry.close();
        auto *catalog=qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QTRY_VERIFY(catalog->ready());
        const auto finish=qScopeGuard([&]{
            QDBusInterface api("org.frankenstein.NativeProbeReopen","/Probe","org.frankenstein.NativeProbe");
            if(api.isValid()) api.call("Finish");
        });
        manager.launchApplication("org.frankenstein.NativeProbeReopen.desktop");
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe Reopen").isEmpty(),10000);
        auto *calculator=visualItem(scene.view.contentItem(),"calculator-window");
        QVERIFY(calculator);
        QVERIFY(QMetaObject::invokeMethod(calculator,"open"));
        QTRY_VERIFY(calculator->isVisible());
        QSignalSpy ended(&manager,&NativeManager::sessionEnded);
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(),"restartDesktop"));
        // The application was asked to close, and did; then the desktop ended for a restart.
        QTRY_VERIFY_WITH_TIMEOUT(first(manager,"Native Probe Reopen").isEmpty(),5000);
        QTRY_COMPARE(ended.count(),1);
        QCOMPARE(ended.at(0).at(0).toInt(),NativeManager::RestartDesktopExit);
        QFile note(scene.files.path()+"/profile/reopen-after-restart.json");
        QVERIFY(note.open(QIODevice::ReadOnly));
        const auto saved=QJsonDocument::fromJson(note.readAll()).object();
        note.close();
        QCOMPARE(saved.value("applications").toArray(),QJsonArray{"org.frankenstein.NativeProbeReopen.desktop"});
        QVERIFY(saved.value("shell").toArray().contains("calculator"));
        // Standing in for the next desktop: it opens them again.
        QVERIFY(QMetaObject::invokeMethod(calculator,"close"));
        QTRY_VERIFY(!calculator->isVisible());
        manager.reopenAfterRestart();
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Native Probe Reopen").isEmpty(),10000);
        QTRY_VERIFY(calculator->isVisible());
        QVERIFY(!note.exists());
    }
    // After an update the App Store, a program of its own, closes and opens on the new version.
    void appStoreReopensAfterAnUpdate()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess store;
        const auto stop=qScopeGuard([&]{if(store.state()!=QProcess::NotRunning){store.kill();store.waitForFinished(3000);}});
        store.setProcessEnvironment(scene.childEnvironment());
        store.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Store","--app-id=org.platinumreality.AppStore"});
        QVERIFY(store.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Store").isEmpty());
        // Applications that aren't the App Store are left alone.
        QProcess other;
        const auto stopOther=qScopeGuard([&]{if(other.state()!=QProcess::NotRunning){other.kill();other.waitForFinished(3000);}});
        other.setProcessEnvironment(scene.childEnvironment());
        other.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Other"});
        QVERIFY(other.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Other").isEmpty());
        manager.reopenUpdatedPrograms();
        QTRY_VERIFY_WITH_TIMEOUT(store.state()==QProcess::NotRunning,5000);
        // The new one: the real App Store from this build.
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"App Store").isEmpty(),10000);
        QVERIFY(!first(manager,"Native Probe Other").isEmpty());
        // (The new App Store leaves with this scene's compositor.)
    }
    void applicationsAskForAttentionAndRingTheBellLikeMacOS9()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        auto *attention=manager.findChild<ApplicationAttention *>();
        auto *sounds=qobject_cast<AlertSounds *>(manager.alertSounds());
        QVERIFY(attention && sounds);
        QProcess ask,busy;
        const auto stop=qScopeGuard([&]{for(auto *p:{&ask,&busy})if(p->state()!=QProcess::NotRunning){p->kill();p->waitForFinished(3000);}});
        const auto start=[&](QProcess &process,const QString &name) {
            process.setProcessEnvironment(scene.childEnvironment());
            process.start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            return process.waitForStarted() && QTest::qWaitFor([&]{return !first(manager,"Native Probe "+name).isEmpty();},10000);
        };
        const auto item=[&](const QString &name){return visualItem(scene.view.contentItem(),
            "client-"+QString::number(first(manager,"Native Probe "+name).value("id").toULongLong()));};
        QVERIFY(start(ask,"Ask"));
        QDBusInterface askApi("org.frankenstein.NativeProbeAsk","/Probe","org.frankenstein.NativeProbe");
        // Real input first, so the application has a seat to ask with.
        QTRY_VERIFY(item("Ask") && item("Ask")->hasActiveFocus());
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(askApi),3000);
        QVERIFY(typeAscii(&scene.view,"a"));
        QVERIFY(start(busy,"Busy"));
        QTRY_VERIFY(item("Busy")->hasActiveFocus());
        const auto app=[&](const QString &suffix) {
            for(const auto &value:manager.applications()) if(value.toMap().value("name").toString().endsWith(suffix))return value.toMap();
            return QVariantMap{};
        };
        const auto askName=app("Ask").value("name").toString();
        QVERIFY(!askName.isEmpty());
        // Without the keyboard, asking only marks the application: Busy keeps typing.
        QSignalSpy requested(attention,&ApplicationAttention::attentionRequested);
        askApi.call("RequestActivate");
        QTRY_COMPARE(requested.count(),1);
        QTRY_VERIFY(app("Ask").value("attention").toBool());
        QVERIFY(item("Busy")->hasActiveFocus());
        QVERIFY(app("Busy").value("active").toBool());
        // The Application menu title alternates with the waiting application's icon, and the menu marks it.
        auto *label=visualItem(scene.view.contentItem(),"application-menu");
        QVERIFY(label);
        QTRY_VERIFY_WITH_TIMEOUT(label->property("alternate").toBool(),3000);
        QTRY_VERIFY_WITH_TIMEOUT(!label->property("alternate").toBool(),3000);
        QMetaObject::invokeMethod(scene.view.rootObject(),"showMenu",Q_ARG(QVariant,QVariant(scene.view.rootObject()->property("barEntries").toList().size())));
        QTRY_VERIFY(visualItem(scene.view.contentItem(),"attention-mark-"+askName) &&
                    visualItem(scene.view.contentItem(),"attention-mark-"+askName)->isVisible());
        QVERIFY(capture(scene.view,"attention-application-menu.png"));
        QMetaObject::invokeMethod(scene.view.rootObject(),"closeMenu",Q_ARG(QVariant,true));
        // Coming forward clears it.
        manager.activateApplication(app("Ask").value("id").toULongLong());
        QTRY_VERIFY(app("Ask").value("active").toBool());
        QTRY_VERIFY(!app("Ask").value("attention").toBool());
        // A token the desktop granted brings an application forward, once.
        manager.activateApplication(app("Busy").value("id").toULongLong());
        QTRY_VERIFY(item("Busy")->hasActiveFocus());
        const auto token=attention->grantedToken();
        askApi.call("RequestActivateWithToken",token);
        QTRY_VERIFY(app("Ask").value("active").toBool());
        QTRY_VERIFY(item("Ask")->hasActiveFocus());
        manager.activateApplication(app("Busy").value("id").toULongLong());
        QTRY_VERIFY(item("Busy")->hasActiveFocus());
        askApi.call("RequestActivateWithToken",token);
        QTRY_VERIFY(app("Ask").value("attention").toBool());
        QVERIFY(app("Busy").value("active").toBool());
        // The bell plays the alert sound; silent here, so the menu bar flashes.
        QSignalSpy flashed(sounds,&AlertSounds::flash);
        QSignalSpy played(sounds,&AlertSounds::played);
        QDBusInterface busyApi("org.frankenstein.NativeProbeBusy","/Probe","org.frankenstein.NativeProbe");
        busyApi.call("Beep");
        QTRY_COMPARE(flashed.count()+played.count(),1);
        askApi.call("Finish");busyApi.call("Finish");
        QTRY_COMPARE(ask.state(),QProcess::NotRunning);
        QTRY_COMPARE(busy.state(),QProcess::NotRunning);
    }
    void helpCenterOpensOnceForANewAccountAndFromTheHelpMenu()
    {
        // The installer leaves this marker for the account it creates.
        QTemporaryDir config;
        QVERIFY(config.isValid());
        QVERIFY(QDir().mkpath(config.filePath("platinum-reality")));
        const auto marker = config.filePath("platinum-reality/welcome-pending");
        QFile file(marker);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const auto saved = qEnvironmentVariableIsSet("XDG_CONFIG_HOME") ? qgetenv("XDG_CONFIG_HOME") : QByteArray();
        const auto restore = qScopeGuard([&] {
            saved.isNull() ? qunsetenv("XDG_CONFIG_HOME") : qputenv("XDG_CONFIG_HOME", saved);
        });
        qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
        NativeScene scene;
        QVERIFY(scene.show());
        auto *root = scene.view.rootObject();
        const auto help = [&] { return visualItem(scene.view.contentItem(), "help-window"); };
        const auto body = [&] { return visualItem(scene.view.contentItem(), "help-body")->property("text").toString(); };
        // The first login opens the Help Center by itself, and only once.
        QTRY_VERIFY_WITH_TIMEOUT(help() && help()->isVisible(), 5000);
        QVERIFY(!QFile::exists(marker));
        QVERIFY(body().contains("Welcome to Platinum Dreams"));
        QVERIFY(help()->hasActiveFocus());
        // A link inside a topic, or a row in the topic list, shows another topic.
        QMetaObject::invokeMethod(help(), "show", Q_ARG(QVariant, QVariant(QString("keys"))));
        QTRY_VERIFY(body().contains("Command-Tab"));
        QVERIFY(visualItem(scene.view.contentItem(), "help-topic-keys"));
        QVERIFY(capture(scene.view, "help-center.png"));
        // Escape closes it, and Help ▸ Help Center opens it again at the welcome.
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_VERIFY(!help());
        const auto entries = root->property("barEntries").toList();
        int index = -1;
        for (int i = 0; i < entries.size(); ++i)
            if (entries.at(i).toMap().value("kind").toString() == "help") index = i;
        QVERIFY(index >= 0);
        QVariant items;
        QMetaObject::invokeMethod(root, "shellMenuEntries", Q_RETURN_ARG(QVariant, items), Q_ARG(QVariant, index));
        QCOMPARE(items.toList().value(0).toMap().value("action").toString(), QString("help"));
        QMetaObject::invokeMethod(root, "dispatchShellCommand", Q_ARG(QVariant, QVariant(QString("help"))),
                                  Q_ARG(QVariant, QVariant(0)));
        QTRY_VERIFY(help() && help()->isVisible());
        QVERIFY(body().contains("Welcome to Platinum Dreams"));
    }
    void middleClickPastesThePrimarySelectionAcrossApplications()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        QProcess first_,second,x11;
        const auto stop=qScopeGuard([&]{for(auto *p:{&first_,&second,&x11})if(p->state()!=QProcess::NotRunning){p->kill();p->waitForFinished(3000);}});
        const auto start=[&](QProcess &process,const QString &name,bool viaX11) {
            auto environment=scene.childEnvironment();
            if(viaX11) {
                environment.insert("QT_QPA_PLATFORM","xcb");
                environment.insert("QT_PLUGIN_PATH",QCoreApplication::applicationDirPath()+"/plugins");
                environment.insert("QT_STYLE_OVERRIDE","Frankenstein");
            }
            process.setProcessEnvironment(environment);
            process.start(QCoreApplication::applicationDirPath()+"/native-probe",{name});
            return process.waitForStarted() && QTest::qWaitFor([&]{return !first(manager,"Native Probe "+name).isEmpty();},10000);
        };
        QVERIFY(start(first_,"PrimaryA",false));
        QVERIFY(start(second,"PrimaryB",false));
        QVERIFY(start(x11,"PrimaryX",true));
        const auto api=[](const QString &name){return new QDBusInterface("org.frankenstein.NativeProbe"+name,"/Probe","org.frankenstein.NativeProbe");};
        std::unique_ptr<QDBusInterface> a(api("PrimaryA")),b(api("PrimaryB")),x(api("PrimaryX"));
        QVERIFY(a->isValid() && b->isValid() && x->isValid());
        const auto apiFor=[&](const QString &name)->QDBusInterface &{return name=="PrimaryA"?*a:name=="PrimaryB"?*b:*x;};
        const auto focus=[&](const QString &name) {
            const auto id=first(manager,"Native Probe "+name).value("id").toULongLong();
            manager.activate(id);
            auto *item=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
            // The client's own window activation must arrive too, before input is sent to it.
            return item && QTest::qWaitFor([&]{return item->hasActiveFocus();},3000) &&
                   QTest::qWaitFor([&]{return probeAcceptsTextInput(apiFor(name));},3000) ? item : nullptr;
        };
        const auto middleClick=[&](QWaylandQuickItem *item) {
            const auto point=item->mapToScene(item->mapFromSurface(QPointF(120,120))).toPoint();
            QTest::mouseMove(&scene.view,point);
            QTest::qWait(30);
            QTest::mouseClick(&scene.view,Qt::MiddleButton,{},point);
        };
        const auto text=[&](QDBusInterface &probe) {
            // Pasting needs the compositor to service the transfer: never block on it.
            QDBusPendingReply<QString> reply=probe.asyncCall("Text");
            if(!QTest::qWaitFor([&]{return reply.isFinished();},2000) || reply.isError())
                return QString("<inspection unavailable>");
            return reply.value();
        };
        // Wayland to Wayland.
        QVERIFY(focus("PrimaryA"));
        a->call("SetSelection",QString::fromUtf8("primary ✓ wayland"));
        QTest::qWait(150);
        auto *itemB=focus("PrimaryB");
        QVERIFY(itemB);
        middleClick(itemB);
        QTRY_VERIFY2(text(*b).contains(QString::fromUtf8("primary ✓ wayland")),qPrintable(text(*b)));
        // Wayland to X11, through the bridge.
        auto *itemX=focus("PrimaryX");
        QVERIFY(itemX);
        middleClick(itemX);
        QTRY_VERIFY2(text(*x).contains(QString::fromUtf8("primary ✓ wayland")),qPrintable(text(*x)));
        // X11 to Wayland.
        x->call("SetSelection",QString::fromUtf8("primary ✓ x11"));
        QTest::qWait(300);
        auto *itemA=focus("PrimaryA");
        QVERIFY(itemA);
        middleClick(itemA);
        QTRY_VERIFY2(text(*a).contains(QString::fromUtf8("primary ✓ x11")),qPrintable(text(*a)));
        for(auto *probe:{a.get(),b.get(),x.get()})probe->call("Finish");
        QTRY_COMPARE(first_.state(),QProcess::NotRunning);
        QTRY_COMPARE(second.state(),QProcess::NotRunning);
        QTRY_COMPARE(x11.state(),QProcess::NotRunning);
    }
    void typingOnTheDesktopSelectsAnIconByName()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        auto *items=qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(items);
        for(const auto *name:{"Mail","Mailbox Notes","QuickTime Player"}) {
            QFile file(items->directory()+"/"+name);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        items->refresh();
        QVERIFY(manager.activateDesktop());
        QTRY_VERIFY(manager.desktopActive());
        QTRY_VERIFY(scene.view.rootObject()->hasActiveFocus());
        items->clearSelection();
        // Typed together, letters build one name.
        QVERIFY(typeAscii(&scene.view,"mailb"));
        QTRY_COMPARE(items->selectedNames(),QString("Mailbox Notes"));
        // After a pause, typing starts a new name; nothing starts with n, so the next name wins.
        QTest::qWait(1200);
        QVERIFY(typeAscii(&scene.view,"n"));
        QTRY_COMPARE(items->selectedNames(),QString("QuickTime Player"));
        // Command keys are not typing (K: a key no menu command has; Command-M is Make Alias).
        QTest::qWait(1200);
        commandKey(&scene.view,Qt::Key_K,37);
        QTest::qWait(100);
        QCOMPARE(items->selectedNames(),QString("QuickTime Player"));
    }
    void retainedClipboardOffersKeepTheirOriginalData()
    {
        // An application keeps its offer for clipboard A, the clipboard becomes B, and it then
        // pastes from the offer for A. It must get A, never B. The reader is a real window: the
        // desktop takes keyboard focus back from a surface that is not one.
        QGuiApplication::clipboard()->clear(); // No earlier test's shell copy.
        NativeScene scene;
        QVERIFY(scene.show());
        auto *clipboard = qobject_cast<Clipboard *>(scene.manager->clipboard());
        QVERIFY(clipboard && clipboard->active());
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        QTest::qWait(300); // Any clipboard offered with the keyboard has arrived.
        bool offered = false;
        const int previous = paste.latest("selection ", 0).mid(10).toInt(&offered);
        clipboard->copyText("original offer A");
        const int alpha = pasteOffer(paste, offered ? previous : -1);
        QVERIFY2(alpha >= 0, qPrintable(paste.lines.join(" | ")));
        clipboard->copyText("new offer B");
        const int bravo = pasteOffer(paste, alpha);
        QVERIFY2(bravo >= 0, qPrintable(paste.lines.join(" | ")));
        QVERIFY(paste.send(QString("read %1 text/plain;charset=utf-8").arg(alpha)));
        QCOMPARE(paste.next("data"), QString("data %1 16 original_offer_A 0").arg(alpha));
        QVERIFY(paste.send(QString("read %1 text/plain;charset=utf-8").arg(bravo)));
        QCOMPARE(paste.next("data"), QString("data %1 11 new_offer_B 0").arg(bravo));
    }
    void retainedClipboardHistoryHasCountAndByteBudgets_data()
    {
        QTest::addColumn<int>("size");
        QTest::addColumn<int>("copies");
        QTest::newRow("count") << 32 << 33;
        QTest::newRow("bytes") << 4 * 1024 * 1024 << 17;
    }
    void retainedClipboardHistoryHasCountAndByteBudgets()
    {
        QFETCH(int, size);
        QFETCH(int, copies);
        QGuiApplication::clipboard()->clear();
        NativeScene scene;
        QVERIFY(scene.show());
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        const auto copy = [&](char byte) {
            auto *data = new QMimeData;
            data->setData("application/x-retention-budget-test", QByteArray(size, byte));
            QGuiApplication::clipboard()->setMimeData(data);
        };
        copy('a');
        const int first = pasteOffer(paste, -1);
        QVERIFY(first >= 0);
        for (int i = 1; i < copies; ++i)
            copy('b');
        const int latest = pasteOffer(paste, first);
        QVERIFY(latest > first);
        QVERIFY(paste.send(QString("read %1 application/x-retention-budget-test").arg(first)));
        QCOMPARE(paste.next("data"), QString("data %1 0 - 0").arg(first));
        QVERIFY(paste.send(QString("read %1 application/x-retention-budget-test").arg(latest)));
        QCOMPARE(paste.next("data"), QString("data %1 %2 bbbbbbbbbbbbbbbb 1").arg(latest).arg(size));
    }
    void ordinaryClipboardRetentionUsesOnePipeAndSkipsSupersededSources()
    {
        QGuiApplication::clipboard()->clear();
        NativeScene scene;
        QVERIFY(scene.show());
        auto *clipboard = qobject_cast<Clipboard *>(scene.manager->clipboard());
        QVERIFY(clipboard && clipboard->active());
        OwnedProcess source;
        QVERIFY2(startPasteProbe(source, scene), qPrintable(source.lines.join(" | ")));
        const auto diagnostic = qScopeGuard([&] {
            if (QTest::currentTestFailed())
                qInfo() << source.lines;
        });
        QVERIFY(source.send("copy 0 held-0"));
        QVERIFY(!source.next("copy-send 0").isEmpty());
        const auto fds = [] { return openPipes(); };
        const int before = fds();
        for (int i = 1; i < 16; ++i)
        {
            QVERIFY(source.send(QString("copy %1 held-%1\nsync").arg(i)));
            QVERIFY(!source.next("synced").isEmpty());
            QVERIFY(!source.latest(QString("copy-cancelled %1").arg(i - 1), 0).isEmpty());
            QVERIFY2(fds() <= before + 2, "Ordinary copy churn grew the compositor's retention pipes");
        }
        for (int i = 1; i < 16; ++i)
            QVERIFY(!source.lines.contains(QString("copy-send %1").arg(i)));
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_J, {}, 36, "j");
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_J, {}, 36);
        QVERIFY(!source.next("key 36 1").isEmpty());
        // SIGPIPE is NOT ignored in this producer. Closing the old read FD
        // rather than draining would kill it here, also losing the new copy.
        QVERIFY(source.send("finish-copy 0"));
        QCOMPARE(source.next("copy-finished 0 "), QString("copy-finished 0 6"));
        QVERIFY(!source.next("copy-send 15").isEmpty());
        for (int i = 1; i < 15; ++i)
            QVERIFY(!source.lines.contains(QString("copy-send %1").arg(i)));
        QVERIFY(source.send("finish-copy 15"));
        QCOMPARE(source.next("copy-finished 15 "), QString("copy-finished 15 7"));
        QTRY_COMPARE(clipboard->text(), QString("held-15"));
        QVERIFY(source.send("destroy-copy 15\nsync"));
        QVERIFY(!source.next("synced").isEmpty());
        QTRY_VERIFY(fds() <= before);
        const int offer = pasteOffer(source, -1);
        QVERIFY(offer >= 0);
        QVERIFY(source.send(QString("read %1 text/plain").arg(offer)));
        QCOMPARE(source.next("data"), QString("data %1 7 held-15 0").arg(offer));
        // An ordinary wl_data_device clear also forgets cached bytes and
        // already advertised snapshots; they must not reappear on new focus.
        QVERIFY(source.send("clear-copy\nsync"));
        QVERIFY(!source.next("synced").isEmpty());
        QTRY_COMPARE(clipboard->kind(), QString("none"));
        QVERIFY(source.send(QString("read %1 text/plain").arg(offer)));
        QCOMPARE(source.next("data"), QString("data %1 0 - 0").arg(offer));
    }
    void automaticRetentionBudgetDoesNotTruncateALiveApplicationsPaste()
    {
        QGuiApplication::clipboard()->clear();
        NativeScene scene;
        QVERIFY(scene.show());
        auto *clipboard = qobject_cast<Clipboard *>(scene.manager->clipboard());
        QVERIFY(clipboard && clipboard->active());
        QProcess app;
        const auto cleanup = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning)
            {
                app.kill();
                app.waitForFinished(3000);
            }
        });
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"ClipLimit"});
        QTRY_VERIFY(!first(*scene.manager, "Native Probe ClipLimit").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeClipLimit", "/Probe",
                           "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(api));
        const int size = 65 * 1024 * 1024;
        api.call("SetLargeClipboard", size);
        QTRY_COMPARE_WITH_TIMEOUT(clipboard->text(), QString("large-copy description"), 15000);
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        const int live = pasteOffer(paste, -1);
        QVERIFY(live >= 0);
        QVERIFY(paste.send(QString("read %1 application/x-platinum-large-copy").arg(live)));
        QCOMPARE(paste.next("data", 15000), QString("data %1 %2 LLLLLLLLLLLLLLLL 1").arg(live).arg(size));
        api.call("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
        const int retained = pasteOffer(paste, live);
        QVERIFY(retained > live);
        QVERIFY(paste.send(QString("read %1 application/x-platinum-large-copy").arg(retained)));
        QCOMPARE(paste.next("data"), QString("data %1 0 - 0").arg(retained));
        QVERIFY(paste.send(QString("read %1 text/plain").arg(retained)));
        QCOMPARE(paste.next("data"), QString("data %1 22 large-copy_descr 0").arg(retained));
    }
    void aStalledPasteNeverBlocksTheDesktop()
    {
        // A paste from the compositor-owned clipboard whose reader stops reading, then goes away
        // mid-transfer. Its pipe fills; the compositor must go on running and delivering input.
        QGuiApplication::clipboard()->clear(); // No earlier test's shell copy.
        NativeScene scene;
        QVERIFY(scene.show());
        retainLargeClipboard(scene);
        if (QTest::currentTestFailed())
            return;
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        const int offer = pasteOffer(paste);
        QVERIFY2(offer >= 0, qPrintable(paste.lines.join(" | ")));
        {
            Heartbeat heartbeat(paste.input());
            QVERIFY(paste.send(QString("stall %1 text/plain").arg(offer)));
            QCOMPARE(paste.next("stalling"), QString("stalling 1"));
            QVERIFY(paste.send("sync"));
            QVERIFY(!paste.next("synced", 10000).isEmpty());
            // While the reader is still stalled: input reaches the application, and the
            // compositor's thread keeps running.
            QTest::keyClick(&scene.view, Qt::Key_A);
            QVERIFY(!paste.next("key 30 ").isEmpty());
            QTest::qWait(1500);
            QVERIFY2(heartbeat.releases() == 0 && heartbeat.worst() < 1000,
                     qPrintable(QString("The compositor stopped for %1 ms").arg(heartbeat.worst())));
        }
        QVERIFY(paste.send("drop"));
        QCOMPARE(paste.next("dropped"), QString("dropped 1"));
        // Still serving the whole clipboard, from the same offer.
        QVERIFY(paste.send(QString("read %1 text/plain").arg(offer)));
        QCOMPARE(paste.next("data", 20000), QString("data %1 4194304 pppppppppppppppp 1").arg(offer));
    }
    void aPasteClosedAtOnceNeverKillsTheDesktop()
    {
        // Readers that close their end before anything is written, as a crashed application's
        // does. The compositor's writes then fail with EPIPE, and SIGPIPE, which the desktop does
        // not ignore, would kill it.
        QGuiApplication::clipboard()->clear(); // No earlier test's shell copy.
        NativeScene scene;
        QVERIFY(scene.show());
        retainLargeClipboard(scene);
        if (QTest::currentTestFailed())
            return;
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        const int offer = pasteOffer(paste);
        QVERIFY2(offer >= 0, qPrintable(paste.lines.join(" | ")));
        for (int i = 0; i < 20; ++i)
        {
            QVERIFY(paste.send(QString("close %1 text/plain").arg(offer)));
            QCOMPARE(paste.next("closed"), QString("closed %1").arg(offer));
        }
        QTest::qWait(500);
        QVERIFY(paste.send(QString("read %1 text/plain").arg(offer)));
        QCOMPARE(paste.next("data", 20000), QString("data %1 4194304 pppppppppppppppp 1").arg(offer));
    }
    void manyStalledPastesUseBoundedResources()
    {
        // 64 pastes stalled at once. The compositor keeps running, its writers stay few, and all
        // of them let go when the readers go away.
        QGuiApplication::clipboard()->clear(); // No earlier test's shell copy.
        NativeScene scene;
        QVERIFY(scene.show());
        retainLargeClipboard(scene);
        if (QTest::currentTestFailed())
            return;
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        const int offer = pasteOffer(paste);
        QVERIFY2(offer >= 0, qPrintable(paste.lines.join(" | ")));
        const int before = threadCount();
        constexpr int stalled = 64;
        {
            Heartbeat heartbeat(paste.input());
            QString commands;
            for (int i = 0; i < stalled; ++i)
                commands += QString("stall %1 text/plain\n").arg(offer);
            QVERIFY(paste.send(commands + "sync"));
            QVERIFY2(!paste.next(QString("stalling %1").arg(stalled)).isEmpty(), qPrintable(paste.lines.join(" | ")));
            QVERIFY(!paste.next("synced", 20000).isEmpty());
            QTest::keyClick(&scene.view, Qt::Key_A);
            QVERIFY(!paste.next("key 30 ").isEmpty());
            QTest::qWait(1000);
            QVERIFY2(heartbeat.releases() == 0 && heartbeat.worst() < 1000,
                     qPrintable(QString("The compositor stopped for %1 ms").arg(heartbeat.worst())));
            // A bounded number of writers (with room for the desktop's own threads), however many
            // readers stall.
            const int during = threadCount();
            QVERIFY2(during - before <= 12,
                     qPrintable(QString("%1 threads for %2 stalled pastes, %3 before").arg(during).arg(stalled).arg(before)));
        }
        QVERIFY(paste.send("drop"));
        QCOMPARE(paste.next("dropped"), QString("dropped %1").arg(stalled));
        QTRY_VERIFY_WITH_TIMEOUT(threadCount() - before <= 2, 5000);
        QVERIFY(paste.send(QString("read %1 text/plain").arg(offer)));
        QCOMPARE(paste.next("data", 20000), QString("data %1 4194304 pppppppppppppppp 1").arg(offer));
    }
    void explicitToolClearCancelsPendingCopiesWithoutADataDevice()
    {
        QGuiApplication::clipboard()->clear();
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard && clipboard->active());
        QProcess raw;
        const auto cleanup = qScopeGuard([&] {
            if (raw.state() != QProcess::NotRunning)
            {
                raw.kill();
                raw.waitForFinished(3000);
            }
        });
        raw.setProcessEnvironment(scene.childEnvironment());
        raw.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QTRY_VERIFY(!first(manager, "Pointer Probe").isEmpty());
        const auto id = first(manager, "Pointer Probe").value("id").toULongLong();
        manager.activate(id);
        auto *item = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QTRY_VERIFY(item && item->hasActiveFocus());
        // Neither this pointer-only window nor the tool binds wl_data_device.
        OwnedProcess tool;
        QVERIFY(tool.start(QCoreApplication::applicationDirPath() + "/data-control-probe",
                           scene.childEnvironment()));
        QVERIFY(!tool.next("ready").isEmpty());
        clipboard->copyText("deferred shell copy");
        QVERIFY(tool.send("clear\nsync"));
        QVERIFY(!tool.next("synced").isEmpty());
        QCOMPARE(clipboard->kind(), QString("none"));
        clipboard->copyText("another deferred shell copy");
        const auto deferred = clipboard->beginToolCopy();
        QVERIFY(deferred);
        QVERIFY(tool.send("copy 0 older-tool"));
        QVERIFY(!tool.next("send 0").isEmpty());
        const auto before = clipboard->selectionGeneration();
        QVERIFY(tool.send("clear\nsync"));
        QVERIFY(!tool.next("synced").isEmpty());
        QVERIFY(!tool.latest("cancelled 0").isEmpty());
        QTRY_VERIFY(clipboard->selectionGeneration() > before);
        QCOMPARE(clipboard->kind(), QString("none"));
        QVERIFY(clipboard->selectionMimeTypes().isEmpty());
        auto stale = std::make_unique<QMimeData>();
        stale->setText("stale deferred completion");
        QVERIFY(!clipboard->setSelectionFromTool(deferred, std::move(stale)));
        QVERIFY(tool.send("finish 0\nsync"));
        QCOMPARE(tool.next("finished 0 "), QString("finished 0 -1"));
        QVERIFY(!tool.next("synced").isEmpty());
        QCOMPARE(clipboard->kind(), QString("none"));
        // A later real copy must still work; clearing does not disable the adapter.
        QVERIFY(tool.send("copy 1 after-clear"));
        QVERIFY(!tool.next("send 1").isEmpty());
        QVERIFY(tool.send("finish 1"));
        QVERIFY(!tool.next("finished 1 ").isEmpty());
        // Still deferred until a clipboard-capable client gets focus.
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        QTRY_COMPARE(clipboard->text(), QString("after-clear"));
        const int offer = pasteOffer(paste, -1);
        QVERIFY(offer >= 0);
        QVERIFY(paste.send(QString("read %1 text/plain").arg(offer)));
        QCOMPARE(paste.next("data"), QString("data %1 11 after-clear 0").arg(offer));
    }
    void explicitToolClearForgetsLiveAndRetainedApplicationCopies()
    {
        QGuiApplication::clipboard()->clear();
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard && clipboard->active());
        QProcess app;
        const auto cleanup = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning)
            {
                app.kill();
                app.waitForFinished(3000);
            }
        });
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"ClipClear"});
        QTRY_VERIFY(!first(manager, "Native Probe ClipClear").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeClipClear", "/Probe",
                           "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(api));
        OwnedProcess tool;
        QVERIFY(tool.start(QCoreApplication::applicationDirPath() + "/data-control-probe",
                           scene.childEnvironment()));
        QVERIFY(!tool.next("ready").isEmpty());
        api.call("SetClipboard", QString("live application copy"));
        QTRY_COMPARE(clipboard->text(), QString("live application copy"));
        const auto before = clipboard->selectionGeneration();
        QVERIFY(tool.send("clear\nsync"));
        QVERIFY(!tool.next("synced").isEmpty());
        QTRY_VERIFY(clipboard->selectionGeneration() > before);
        QCOMPARE(clipboard->kind(), QString("none"));
        QVERIFY(clipboard->selectionMimeTypes().isEmpty());
        const auto contents = [&] {
            QDBusPendingReply<QString> reply = api.asyncCall("Clipboard");
            return QTest::qWaitFor([&] { return reply.isFinished(); }, 2000) && !reply.isError()
                       ? reply.value() : QString("<inspection failed>");
        };
        QTRY_COMPARE(contents(), QString());
        // After the owner exits, a future focus must not recover Qt's old retained data.
        api.call("SetClipboard", QString("retained application copy"));
        QTRY_COMPARE(clipboard->text(), QString("retained application copy"));
        api.call("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
        QCOMPARE(clipboard->text(), QString("retained application copy"));
        const auto retained = clipboard->selectionGeneration();
        QVERIFY(tool.send("clear\nsync"));
        QVERIFY(!tool.next("synced").isEmpty());
        QTRY_VERIFY(clipboard->selectionGeneration() > retained);
        QCOMPARE(clipboard->kind(), QString("none"));
        OwnedProcess paste;
        QVERIFY2(startPasteProbe(paste, scene), qPrintable(paste.lines.join(" | ")));
        QVERIFY(paste.send("sync"));
        QVERIFY(!paste.next("synced").isEmpty());
        QVERIFY2(paste.latest("selection ").isEmpty() ||
                     paste.latest("selection ") == "selection none",
                 qPrintable(paste.lines.join(" | ")));
        clipboard->copyText("new copy after clear");
        const int offer = pasteOffer(paste, -1);
        QVERIFY(offer >= 0);
        QVERIFY(paste.send(QString("read %1 text/plain;charset=utf-8").arg(offer)));
        QCOMPARE(paste.next("data"), QString("data %1 20 new_copy_after_c 0").arg(offer));
    }
    void slowClipboardToolsRespectNewerCopyIntents()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard && clipboard->active());
        QProcess app, raw;
        const auto cleanup = qScopeGuard(
            [&]
            {
                for (auto *p : {&app, &raw})
                    if (p->state() != QProcess::NotRunning)
                    {
                        p->kill();
                        p->waitForFinished(3000);
                    }
            });
        app.setProcessEnvironment(scene.childEnvironment());
        const auto launch = [&]
        { app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"ClipOrder"}); };
        launch();
        QTRY_VERIFY(!first(manager, "Native Probe ClipOrder").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeClipOrder", "/Probe",
                           "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(api));
        api.call("SetClipboard", QString("initial application copy"));
        QTRY_COMPARE(clipboard->text(), QString("initial application copy"));
        OwnedProcess tool;
        QVERIFY(tool.start(QCoreApplication::applicationDirPath() + "/data-control-probe",
                           scene.childEnvironment()));
        QVERIFY(!tool.next("ready").isEmpty());
        const auto diagnostic = qScopeGuard(
            [&]
            {
                if (QTest::currentTestFailed())
                    qInfo() << tool.lines;
            });
        const auto claim = [&](int index, const QString &value)
        {
            return tool.send(QString("copy %1 %2").arg(index).arg(value)) &&
                   !tool.next(QString("send %1").arg(index)).isEmpty();
        };
        const auto finish = [&](int index)
        {
            return tool.send(QString("finish %1").arg(index)) &&
                   !tool.next(QString("finished %1 ").arg(index)).isEmpty() &&
                   !tool.latest(QString("cancelled %1").arg(index)).isEmpty() &&
                   tool.send("sync") && !tool.next("synced").isEmpty();
        };
        // Release the OLD pipe only after the NEW application copy is observed.
        // Cancellation is a completion barrier, not a timing-only sleep.
        QVERIFY(claim(0, "stale-tool"));
        api.call("SetClipboard", QString("newer application copy"));
        QTRY_COMPARE(clipboard->text(), QString("newer application copy"));
        QVERIFY(finish(0));
        QCOMPARE(clipboard->text(), QString("newer application copy"));

        QVERIFY(claim(1, "older-tool"));
        QVERIFY(claim(2, "newer-tool"));
        QVERIFY(finish(2));
        QTRY_COMPARE(clipboard->text(), QString("newer-tool"));
        QVERIFY(finish(1));
        QCOMPARE(clipboard->text(), QString("newer-tool"));

        api.call("SetClipboard", QString("application about to quit"));
        QTRY_COMPARE(clipboard->text(), QString("application about to quit"));
        QVERIFY(claim(3, "valid-after-application-exit"));
        api.call("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
        QVERIFY(finish(3));
        QTRY_COMPARE(clipboard->text(), QString("valid-after-application-exit"));

        launch();
        QTRY_VERIFY(!first(manager, "Native Probe ClipOrder").isEmpty());
        QDBusInterface again("org.frankenstein.NativeProbeClipOrder", "/Probe",
                             "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(again));
        QVERIFY(claim(4, "older-than-clear"));
        again.call("ClearClipboard");
        QTRY_COMPARE(clipboard->kind(), QString("none"));
        QVERIFY(finish(4));
        QCOMPARE(clipboard->kind(), QString("none"));

        QVERIFY(claim(5, "older-than-deferred-shell"));
        raw.setProcessEnvironment(scene.childEnvironment());
        raw.start(QCoreApplication::applicationDirPath() + "/pointer-probe");
        QTRY_VERIFY(!first(manager, "Pointer Probe").isEmpty());
        const auto rawId = first(manager, "Pointer Probe").value("id").toULongLong();
        manager.activate(rawId);
        auto *item = visualItem(scene.view.contentItem(), "client-" + QString::number(rawId));
        // A shell copy is deferred only while the seat's keyboard focus is the raw client, which
        // has no data device. Its window item can have focus a moment before the seat does, and
        // then the copy is offered at once (gate 25b's full run), so wait for the seat too.
        const auto rawHasKeyboard = [&]
        {
            auto *focus = scene.compositor.defaultSeat()->keyboardFocus();
            return focus && focus->client() && focus->client()->processId() == raw.processId();
        };
        QTRY_VERIFY(item && item->hasActiveFocus());
        QTRY_VERIFY(rawHasKeyboard());
        clipboard->copyText("newer deferred shell copy");
        QVERIFY(finish(5));
        const auto id = first(manager, "Native Probe ClipOrder").value("id").toULongLong();
        manager.activate(id);
        QTRY_VERIFY(probeAcceptsTextInput(again));
        QTRY_COMPARE(clipboard->text(), QString("newer deferred shell copy"));
        commandKey(&scene.view, Qt::Key_V, 47);
        const auto pasted = [&]
        {
            QDBusPendingReply<QString> reply = again.asyncCall("Text");
            return QTest::qWaitFor([&] { return reply.isFinished(); }, 2000) && !reply.isError()
                       ? reply.value()
                       : QString();
        };
        QTRY_COMPARE(pasted(), QString("newer deferred shell copy"));
        // A later tool intent also supersedes an older deferred shell copy,
        // even when that tool exits before providing data. Do not resurrect
        // the deferred value when keyboard focus returns to a capable client.
        manager.activate(rawId);
        QTRY_VERIFY(item && item->hasActiveFocus());
        QTRY_VERIFY(rawHasKeyboard());
        // Every seat focus change from here until the check, printed only if the test fails.
        QStringList focusChanges;
        const auto focusLog = connect(scene.compositor.defaultSeat(), &QWaylandSeat::keyboardFocusChanged, &manager,
                                      [&](QWaylandSurface *focus, QWaylandSurface *)
                                      {
                                          focusChanges << QString("%1 ms: %2").arg(QDateTime::currentMSecsSinceEpoch() % 100000).arg(
                                              focus && focus->client() ? QString::number(focus->client()->processId())
                                                                       : QString("none"));
                                      });
        const auto focusReport = qScopeGuard([&] {
            disconnect(focusLog);
            if (QTest::currentTestFailed())
                qInfo() << "seat focus changes (raw pid" << raw.processId() << "):" << focusChanges;
        });
        focusChanges << QString("%1 ms: copy").arg(QDateTime::currentMSecsSinceEpoch() % 100000);
        clipboard->copyText("superseded deferred shell copy");
        QVERIFY(claim(6, "abandoned-source"));
        // Qt announces the shell's clipboard again when the desktop's window regains focus (gate
        // 26 caught one under load). That is the same old copy, not a newer one than the tool's.
        emit QGuiApplication::clipboard()->dataChanged();
        focusChanges << QString("%1 ms: claimed").arg(QDateTime::currentMSecsSinceEpoch() % 100000);
        QVERIFY(tool.send("destroy 6\nsync"));
        QVERIFY(!tool.next("synced").isEmpty());
        focusChanges << QString("%1 ms: activate").arg(QDateTime::currentMSecsSinceEpoch() % 100000);
        manager.activate(id);
        QTRY_VERIFY(probeAcceptsTextInput(again));
        QCOMPARE(clipboard->text(), QString("newer deferred shell copy"));
        QVERIFY(claim(7, "last-valid-copy"));
        QVERIFY(finish(7));
        QTRY_COMPARE(clipboard->text(), QString("last-valid-copy"));
        again.call("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
    }
    // The compositor's open pipes. Counting every file handle was flaky (1 run in 5 on 0.58 too,
    // 2026-12-31): icon loading, D-Bus and the X11 bridge open and close their own while a test runs.
    static int openPipes()
    {
        int pipes = 0;
        for (const auto &entry : QDir("/proc/self/fd").entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System))
            if (entry.readSymLink().startsWith("pipe:"))
                ++pipes;
        return pipes;
    }
    void supersededClipboardReadersCloseTheirPipes()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto *clipboard = qobject_cast<Clipboard *>(scene.manager->clipboard());
        QVERIFY(clipboard && clipboard->active());
        OwnedProcess tool;
        QVERIFY(tool.start(QCoreApplication::applicationDirPath() + "/data-control-probe",
                           scene.childEnvironment()));
        QVERIFY(!tool.next("ready").isEmpty());
        const auto diagnostic = qScopeGuard(
            [&]
            {
                if (QTest::currentTestFailed())
                    qInfo() << tool.lines;
            });
        const auto fds = [] { return openPipes(); };
        const auto before = fds();
        for (int i = 0; i < 16; ++i)
        {
            QVERIFY(tool.send(QString("copy %1 held-%1").arg(i)));
            QVERIFY(!tool.next(QString("send %1").arg(i)).isEmpty());
            if (i)
            {
                QVERIFY(!tool.latest(QString("cancelled %1").arg(i - 1)).isEmpty());
                QVERIFY(tool.send(QString("finish %1").arg(i - 1)));
                QCOMPARE(tool.next(QString("finished %1 ").arg(i - 1)),
                         QString("finished %1 -1").arg(i - 1));
            }
            QVERIFY2(fds() <= before + 3,
                     "Superseded tool copies left their read pipes open in the compositor");
        }
        QVERIFY(tool.send("finish 15"));
        QVERIFY(!tool.next("finished 15 ").isEmpty());
        QTRY_COMPARE(clipboard->text(), QString("held-15"));
        QTRY_VERIFY(fds() <= before + 1);
    }
    void commandLineClipboardToolsReadAndWriteTheClipboard()
    {
        // wl-paste / wl-copy (wl-clipboard), as terminal programs use them: no window of their own.
        if(!QFileInfo::exists("/usr/bin/wl-paste")) QSKIP("wl-clipboard is not installed.");
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath()+"/native-probe",{"ClipCli"});
        const auto stop=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        QTRY_VERIFY(!first(manager,"Native Probe ClipCli").isEmpty());
        QDBusInterface api("org.frankenstein.NativeProbeClipCli","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(api),3000);
        api.call("SetClipboard",QString::fromUtf8("from an application ✓"));
        QTest::qWait(300);
        const auto windowsBefore=manager.snapshot().value("windows").toList().size();
        const auto run=[&](const QString &program,const QStringList &arguments,const QByteArray &input,QByteArray *output) {
            QProcess tool;
            tool.setProcessEnvironment(scene.childEnvironment());
            tool.start(program,arguments);
            if(!tool.waitForStarted())return -2;
            if(!input.isEmpty()){tool.write(input);tool.closeWriteChannel();}
            // The compositor lives in this process: keep its loop running while the tool works.
            // wl-copy forks to serve its copy; that child must finish too once its copy is taken.
            if(!QTest::qWaitFor([&]{return tool.state()==QProcess::NotRunning;},5000)){tool.kill();tool.waitForFinished(2000);return -1;}
            if(output)*output=tool.readAllStandardOutput();
            qInfo().noquote()<<program<<"stderr:"<<tool.readAllStandardError().left(300);
            return tool.exitCode();
        };
        QByteArray pasted;
        const int pasteExit=run("/usr/bin/wl-paste",{"--no-newline"},{},&pasted);
        qInfo()<<"wl-paste exit"<<pasteExit<<"output"<<pasted;
        QCOMPARE(pasteExit,0);
        QCOMPARE(QString::fromUtf8(pasted),QString::fromUtf8("from an application ✓"));
        // No window flashes up for the tool.
        QCOMPARE(manager.snapshot().value("windows").toList().size(),windowsBefore);
        // wl-copy, then an application pastes it. The application keeps the keyboard (wl-copy made
        // a window of its own and kept running before), and wl-copy finishes (run() waits for it).
        QCOMPARE(run("/usr/bin/wl-copy",{},QByteArray("from the command line ✓"),nullptr),0);
        QCOMPARE(manager.snapshot().value("windows").toList().size(),windowsBefore);
        QVERIFY(probeAcceptsTextInput(api));
        // Its background copy server exits once the desktop has taken the copy.
        const auto socket=QByteArray("WAYLAND_DISPLAY=")+scene.compositor.socketName();
        const auto servingCopy=[&] {
            for(const auto &pid:QDir("/proc").entryList(QDir::Dirs)) {
                if(!pid.toInt())continue;
                if(!bytes("/proc/"+pid+"/cmdline").startsWith("/usr/bin/wl-copy"))continue;
                if(bytes("/proc/"+pid+"/environ").split('\0').contains(socket))return true;
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(!servingCopy(),5000);
        commandKey(&scene.view,Qt::Key_V,47);
        const auto text=[&]{QDBusPendingReply<QString> reply=api.asyncCall("Text");
            return QTest::qWaitFor([&]{return reply.isFinished();},2000)&&!reply.isError()?reply.value():QString();};
        QTRY_COMPARE_WITH_TIMEOUT(text(),QString::fromUtf8("from the command line ✓"),5000);
        api.call("Finish");
        QTRY_COMPARE(app.state(),QProcess::NotRunning);
    }
    void outlineDraggingDefersPlacementAndCancelsCleanly()
    {
        NativeScene scene;QVERIFY(scene.show());auto &manager=*scene.manager;
        QProcess probe;probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Outline"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"Native Probe Outline").isEmpty());
        const auto id=first(manager,"Native Probe Outline").value("id").toULongLong();
        manager.moveWindow(id,100,80);manager.activate(id);
        QQuickItem *bar=nullptr;
        QTRY_VERIFY((bar=visualItem(scene.view.contentItem(),"title-bar-"+QString::number(id))));
        QTRY_COMPARE(first(manager,"Native Probe Outline").value("x").toInt(),100);
        QTest::qWait(200);
        const auto start=bar->mapToScene({60,8}).toPoint();
        QTest::mousePress(&scene.view,Qt::LeftButton,{},start);
        QTRY_VERIFY(manager.windowMoveActive());
        QTest::mouseMove(&scene.view,start+QPoint(73,41));
        QTRY_COMPARE(manager.windowMoveRect().topLeft(),QPoint(173,121));
        QCOMPARE(first(manager,"Native Probe Outline").value("x").toInt(),100);
        QCOMPARE(first(manager,"Native Probe Outline").value("y").toInt(),80);
        QVERIFY(capture(scene.view,"classic-outline-drag-preview.png"));
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},start+QPoint(73,41));
        QTRY_VERIFY(!manager.windowMoveActive());
        QTRY_COMPARE(first(manager,"Native Probe Outline").value("x").toInt(),173);
        QTRY_COMPARE(first(manager,"Native Probe Outline").value("y").toInt(),121);
        const auto next=bar->mapToScene({60,8}).toPoint();
        QTest::mousePress(&scene.view,Qt::LeftButton,{},next);
        QTest::mouseMove(&scene.view,next+QPoint(-40,30));
        QTRY_VERIFY(manager.windowMoveActive());QTest::keyClick(&scene.view,Qt::Key_Escape);
        QTRY_VERIFY(!manager.windowMoveActive());
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},next+QPoint(-40,30));
        QCOMPARE(first(manager,"Native Probe Outline").value("x").toInt(),173);
        QCOMPARE(first(manager,"Native Probe Outline").value("y").toInt(),121);
        QTest::mousePress(&scene.view,Qt::LeftButton,{},next);
        QTest::mouseMove(&scene.view,next+QPoint(20,20));
        QTRY_VERIFY(manager.windowMoveActive());
        // A topology replacement cancels the pending position, then rescues real geometry.
        manager.setDisplayLayout(DisplayLayout::single({1120,760}));
        QTRY_VERIFY(!manager.windowMoveActive());
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},next+QPoint(20,20));
        QCOMPARE(first(manager,"Native Probe Outline").value("x").toInt(),173);
        QVERIFY(capture(scene.view,"classic-outline-drag-cancelled.png"));
        QDBusInterface("org.frankenstein.NativeProbeOutline","/Probe","org.frankenstein.NativeProbe").call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
    }
    void titleBarBoxesPressInAndCancelWhenDraggedOff()
    {
        // Mac OS 9.2.2 tracking (Lily Hewitt, 2026-10-22): a box is drawn pressed in only while held over
        // it, and acts only when released over it.
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup = qScopeGuard([&] { if (probe.state() != QProcess::NotRunning) { probe.kill(); probe.waitForFinished(3000); } });
        probe.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Boxes"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(*scene.manager, "Native Probe Boxes").isEmpty());
        const auto id = first(*scene.manager, "Native Probe Boxes").value("id").toULongLong();
        QQuickItem *box = nullptr;
        QTRY_VERIFY((box = visualItem(scene.view.contentItem(), "shade-box-" + QString::number(id))) && box->isVisible());
        // A first click on an inactive window only activates it, and a new window is placed after it
        // maps: press once it is active and has stopped moving (the sanitizer build is slow to settle).
        QTRY_VERIFY(first(*scene.manager, "Native Probe Boxes").value("active").toBool());
        QPoint centre;
        QTRY_VERIFY([&] {
            const auto now = box->mapToScene(QPointF(box->width() / 2, box->height() / 2)).toPoint();
            const bool settled = now == centre;
            centre = now;
            return settled;
        }());
        QTest::qWait(200);
        centre = box->mapToScene(QPointF(box->width() / 2, box->height() / 2)).toPoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, centre);
        QTRY_VERIFY(box->property("down").toBool());
        QVERIFY(capture(scene.view, "title-box-pressed.png"));
        QTest::mouseMove(&scene.view, centre + QPoint(0, 60));
        QTRY_VERIFY(!box->property("down").toBool());
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, centre + QPoint(0, 60));
        QTest::qWait(300);
        QVERIFY(!first(*scene.manager, "Native Probe Boxes").value("collapsed").toBool());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, centre);
        QTRY_VERIFY(first(*scene.manager, "Native Probe Boxes").value("collapsed").toBool());
        QDBusInterface("org.frankenstein.NativeProbeBoxes", "/Probe", "org.frankenstein.NativeProbe").call("Finish");
    }
    void rightClickingTheTitleBarFillsTheScreenAndBack()
    {
        // Lily Hewitt, 2026-10-23: a title bar click fills the screen below the menu bar and puts the
        // window back. 2026-11-16: a right-click does it, not a third click after WindowShade's two.
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup = qScopeGuard([&] { if (probe.state() != QProcess::NotRunning) { probe.kill(); probe.waitForFinished(3000); } });
        probe.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Triple"});
        QVERIFY(probe.waitForStarted());
        const auto window = [&] { return first(*scene.manager, "Native Probe Triple"); };
        QTRY_VERIFY(!window().isEmpty());
        const auto id = window().value("id").toULongLong();
        QTRY_VERIFY(window().value("active").toBool());
        QQuickItem *bar = nullptr;
        QTRY_VERIFY((bar = visualItem(scene.view.contentItem(), "title-bar-" + QString::number(id))));
        // Settled where it was placed, so each click lands on the same title bar.
        QVariantMap before;
        QTRY_VERIFY([&] { const auto now = window(); const bool same = now == before; before = now; return same; }());
        QTest::qWait(200);
        before = window();
        const auto click = [&] { return bar->mapToScene(QPointF(60, bar->height() / 2)).toPoint(); };
        // Two clicks still shade; a third no longer fills, it only begins and ends a move.
        QTest::mouseDClick(&scene.view, Qt::LeftButton, {}, click());
        QTRY_VERIFY(window().value("collapsed").toBool());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, click());
        QTest::qWait(600);
        QVERIFY(window().value("collapsed").toBool());
        QCOMPARE(window().value("width").toInt(), before.value("width").toInt());
        // A right-click on the shaded window rolls it down and fills the screen.
        QTest::mouseClick(&scene.view, Qt::RightButton, {}, click());
        const auto screen = scene.manager->primaryDisplayRect();
        QTRY_VERIFY_WITH_TIMEOUT(!window().value("collapsed").toBool() &&
                                 window().value("width").toInt() == screen.width() - 6, 5000);
        QTRY_COMPARE(window().value("x").toInt(), screen.x());
        QTRY_COMPARE(window().value("y").toInt(), screen.y() + 20);
        QTRY_COMPARE(window().value("height").toInt(), screen.height() - 20 - 27);
        QVERIFY(capture(scene.view, "title-bar-right-click-filled.png"));
        // A right-click again: back where and how big it was.
        QTRY_VERIFY(!window().value("shadeAnimating").toBool());
        QTest::mouseClick(&scene.view, Qt::RightButton, {}, click());
        QTRY_VERIFY_WITH_TIMEOUT(!window().value("collapsed").toBool() &&
                                 window().value("width").toInt() == before.value("width").toInt(), 5000);
        QTRY_COMPARE(window().value("height").toInt(), before.value("height").toInt());
        QTRY_COMPARE(window().value("x").toInt(), before.value("x").toInt());
        QTRY_COMPARE(window().value("y").toInt(), before.value("y").toInt());
        QDBusInterface("org.frankenstein.NativeProbeTriple", "/Probe", "org.frankenstein.NativeProbe").call("Finish");
    }
    void aClickOnAWindowClosesAnOpenMenuAndGoesNoFurther()
    {
        // Lily Hewitt, 2026-10-23: a Control Strip menu stayed open until something was chosen when the
        // click outside it landed on a window. As in Mac OS 9, the click only closes the menu.
        NativeScene scene;
        QVERIFY(scene.show());
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup = qScopeGuard([&] { if (probe.state() != QProcess::NotRunning) { probe.kill(); probe.waitForFinished(3000); } });
        probe.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Dismiss"});
        QVERIFY(probe.waitForStarted());
        const auto window = [&] { return first(*scene.manager, "Native Probe Dismiss"); };
        QTRY_VERIFY(!window().isEmpty() && window().value("active").toBool());
        QVariantMap before;
        QTRY_VERIFY([&] { const auto now = window(); const bool same = now == before; before = now; return same; }());
        const QPoint inside(window().value("x").toInt() + 120, window().value("y").toInt() + 120);
        auto *module = visualItem(scene.view.contentItem(), "control-strip-bluetooth");
        QVERIFY(module);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, module->mapToScene(QPointF(8, 8)).toPoint());
        auto *menu = visualItem(scene.view.contentItem(), "control-strip-menu");
        QTRY_VERIFY(menu->isVisible());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, inside);
        QTRY_VERIFY(!menu->isVisible());
        QVERIFY(!scene.manager->menuOpen());
        // The Apple menu too.
        auto *apple = visualItem(scene.view.contentItem(), "bar-entry-0");
        QVERIFY(apple);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, apple->mapToScene(QPointF(10, 10)).toPoint());
        QTRY_VERIFY(scene.manager->menuOpen());
        // A point of the window clear of the open menu: the Apple menu grew with Stickies and
        // reached down over the window's corner, where a click is a menu choice, not a dismissal.
        auto *popup = visualItem(scene.view.contentItem(), "desktop-menu-popup");
        QVERIFY(popup);
        QTRY_VERIFY(popup->height() > 100); // Laid out.
        const QPoint clear(window().value("x").toInt() + window().value("width").toInt() - 30, inside.y());
        QVERIFY2(!QRectF(popup->mapToScene(QPointF(0, 0)), popup->size()).contains(clear),
                 "The test's click point lies on the open menu");
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, clear);
        QTRY_VERIFY(!scene.manager->menuOpen());
        QDBusInterface("org.frankenstein.NativeProbeDismiss", "/Probe", "org.frankenstein.NativeProbe").call("Finish");
    }
    void theHandheldModuleOffersHandheldDaemonsChoices()
    {
        // Lily Hewitt, 2026-10-23: a Control Strip module for Handheld Daemon with real options, not
        // just a way to open its app. A fake hhd serves what a OneXPlayer G1 reports.
        QTemporaryDir fixture;
        QFile token(fixture.filePath("token"));
        QVERIFY(token.open(QIODevice::WriteOnly) && token.write("strip-token") > 0);
        token.close();
        QProcess daemon;
        const auto stopDaemon = qScopeGuard([&] { daemon.kill(); daemon.waitForFinished(3000); });
        daemon.start("python3", {"-B", QFINDTESTDATA("fake_hhd.py"), QFINDTESTDATA("fixtures/hhd-oxp-g1.json"),
                                 "strip-token", fixture.filePath("posts.log")});
        QVERIFY(daemon.waitForStarted() && daemon.waitForReadyRead(5000));
        qputenv("FRANKENSTEIN_TEST_HHD", "http://127.0.0.1:" + daemon.readLine().trimmed() + " " +
                                             token.fileName().toUtf8());
        const auto unset = qScopeGuard([] { qunsetenv("FRANKENSTEIN_TEST_HHD"); });
        NativeScene scene;
        QVERIFY(scene.show());
        QQuickItem *module = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((module = visualItem(scene.view.contentItem(), "control-strip-handheld")) &&
                                 module->isVisible(), 5000);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, module->mapToScene(QPointF(8, 8)).toPoint());
        auto *menu = visualItem(scene.view.contentItem(), "control-strip-menu");
        QTRY_VERIFY(menu->isVisible());
        // One line per setting, with hhd's current choice; its choices open beside it.
        QQuickItem *controller = nullptr, *power = nullptr;
        QTRY_VERIFY((controller = visualItem(scene.view.contentItem(), "desktop-command-handheld-controller")) &&
                    (power = visualItem(scene.view.contentItem(), "desktop-command-handheld-power")) &&
                    controller->property("modelData").toMap().value("enabled").toBool());
        QCOMPARE(controller->property("modelData").toMap().value("text").toString(), QString("Controller: Hidden"));
        QCOMPARE(power->property("modelData").toMap().value("text").toString(), QString("Power: 8 W"));
        QVERIFY(visualItem(scene.view.contentItem(), "desktop-command-handheld-charge"));
        // The menu is on screen.
        const auto screen = scene.manager->primaryDisplayRect();
        QVERIFY(menu->y() >= screen.y() && menu->y() + menu->height() <= screen.y() + screen.height());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          controller->mapToScene(QPointF(30, controller->height() / 2)).toPoint());
        QQuickItem *xbox = nullptr, *hidden = nullptr;
        QTRY_VERIFY((xbox = visualItem(scene.view.contentItem(), "desktop-command-handheld-uinput")) && xbox->isVisible() &&
                    (hidden = visualItem(scene.view.contentItem(), "desktop-command-handheld-hidden")));
        QVERIFY(hidden->property("modelData").toMap().value("checked").toBool());
        QVERIFY(capture(scene.view, "control-strip-handheld.png"));
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, xbox->mapToScene(QPointF(30, xbox->height() / 2)).toPoint());
        const auto posts = [&] {
            QFile log(fixture.filePath("posts.log"));
            return log.open(QIODevice::ReadOnly) ? log.readAll().trimmed() : QByteArray();
        };
        QTRY_COMPARE(posts(), QByteArray(R"({"controllers.oxp.controller_mode.mode": "uinput"})"));
        QTRY_VERIFY(!menu->isVisible());
    }
    void theBuiltInControllerTurnsOnAndOffFromTheStripAndControlPanels()
    {
        // Lily Hewitt, 2026-11-06: games made the built-in controller player 1 with an external one
        // plugged in. The Handheld module and the Handheld control panel turn it off (hhd's
        // Hidden mode) and on again. A fake hhd serves a OneXPlayer G1, its controller Hidden.
        QTemporaryDir fixture;
        QFile token(fixture.filePath("token"));
        QVERIFY(token.open(QIODevice::WriteOnly) && token.write("builtin-token") > 0);
        token.close();
        QProcess daemon;
        const auto stopDaemon = qScopeGuard([&] { daemon.kill(); daemon.waitForFinished(3000); });
        daemon.start("python3", {"-B", QFINDTESTDATA("fake_hhd.py"), QFINDTESTDATA("fixtures/hhd-oxp-g1.json"),
                                 "builtin-token", fixture.filePath("posts.log")});
        QVERIFY(daemon.waitForStarted() && daemon.waitForReadyRead(5000));
        qputenv("FRANKENSTEIN_TEST_HHD", "http://127.0.0.1:" + daemon.readLine().trimmed() + " " +
                                             token.fileName().toUtf8());
        const auto unset = qScopeGuard([] { qunsetenv("FRANKENSTEIN_TEST_HHD"); });
        const auto posts = [&] {
            QFile log(fixture.filePath("posts.log"));
            return log.open(QIODevice::ReadOnly) ? QString::fromUtf8(log.readAll()).split('\n', Qt::SkipEmptyParts)
                                                 : QStringList();
        };
        NativeScene scene;
        QVERIFY(scene.show());
        auto *handheld = qobject_cast<HandheldDaemon *>(scene.manager->handheld());
        QVERIFY(handheld);
        const auto failure = qScopeGuard([&] {
            if (!QTest::currentTestFailed()) return;
            capture(scene.view, "handheld-builtin-failed.png");
            if (auto *window = visualItem(scene.view.contentItem(), "control-panels-window"))
                qInfo() << "Control Panels visible" << window->isVisible() << "current" << window->property("current")
                        << "entries" << window->property("entries");
            qInfo() << "hhd available" << handheld->available() << "busy" << handheld->busy()
                    << "switchable" << handheld->controllerSwitchable() << "on" << handheld->controllerOn();
        });
        QQuickItem *module = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((module = visualItem(scene.view.contentItem(), "control-strip-handheld")) &&
                                 module->isVisible(), 5000);
        const auto click = [&](QQuickItem *item) {
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, item->mapToScene(QPointF(30, item->height() / 2)).toPoint());
        };
        // The strip: the switch first, under its state.
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, module->mapToScene(QPointF(8, 8)).toPoint());
        auto *menu = visualItem(scene.view.contentItem(), "control-strip-menu");
        QTRY_VERIFY(menu->isVisible());
        QQuickItem *status = nullptr, *toggle = nullptr;
        QTRY_VERIFY((status = visualItem(scene.view.contentItem(), "desktop-command-handheld-builtin-status")) &&
                    (toggle = visualItem(scene.view.contentItem(), "desktop-command-handheld-builtin")) &&
                    toggle->property("modelData").toMap().value("enabled").toBool());
        QCOMPARE(status->property("modelData").toMap().value("text").toString(), QString("Built-in Controller: Off"));
        QCOMPARE(toggle->property("modelData").toMap().value("text").toString(), QString("Turn Built-in Controller On"));
        QVERIFY(capture(scene.view, "control-strip-builtin-controller.png"));
        click(toggle);
        // Nothing was known before it was off: on is Xbox.
        QTRY_COMPARE(posts(), QStringList({R"({"controllers.oxp.controller_mode.mode": "uinput"})"}));
        QTRY_VERIFY(!menu->isVisible());
        QTRY_VERIFY(handheld->controllerOn() && !handheld->busy());
        // The Handheld control panel, from the module's "Handheld…".
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, module->mapToScene(QPointF(8, 8)).toPoint());
        QTRY_VERIFY(menu->isVisible());
        QQuickItem *open = nullptr;
        QTRY_VERIFY((open = visualItem(scene.view.contentItem(), "desktop-command-handheld-panel")) && open->isVisible());
        // Opening the menu under a still pointer opens no submenu by itself (Charge Limit's did).
        QTest::qWait(100);
        QVERIFY(!visualItem(scene.view.contentItem(), "desktop-submenu")->isVisible());
        QTRY_COMPARE(visualItem(scene.view.contentItem(), "desktop-command-handheld-builtin")
                         ->property("modelData").toMap().value("text").toString(), QString("Turn Built-in Controller Off"));
        click(open);
        QQuickItem *panel = nullptr, *on = nullptr, *off = nullptr, *detail = nullptr;
        QTRY_VERIFY((panel = visualItem(scene.view.contentItem(), "handheld-panel")) && panel->isVisible() &&
                    (on = visualItem(scene.view.contentItem(), "handheld-builtin-on")) &&
                    (off = visualItem(scene.view.contentItem(), "handheld-builtin-off")) &&
                    (detail = visualItem(scene.view.contentItem(), "handheld-builtin-detail")));
        QVERIFY(visualItem(scene.view.contentItem(), "control-panel-handheld"));
        QTRY_VERIFY(on->property("checked").toBool() && !off->property("checked").toBool() && off->isEnabled());
        QCOMPARE(detail->property("text").toString(), QString("Games see the built-in controller (as Xbox)."));
        QVERIFY(capture(scene.view, "handheld-panel-on.png"));
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, off->mapToScene(QPointF(8, off->height() / 2)).toPoint());
        QTRY_COMPARE(posts().size(), 2);
        QCOMPARE(posts().last(), QString(R"({"controllers.oxp.controller_mode.mode": "hidden"})"));
        QTRY_VERIFY(off->property("checked").toBool() && !on->property("checked").toBool());
        QTRY_VERIFY(detail->property("text").toString().contains("external controller is player 1"));
        QVERIFY(capture(scene.view, "handheld-panel-off.png"));
        // Back on: the mode it had.
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, on->mapToScene(QPointF(8, on->height() / 2)).toPoint());
        QTRY_COMPARE(posts().size(), 3);
        QCOMPARE(posts().last(), QString(R"({"controllers.oxp.controller_mode.mode": "uinput"})"));
    }
    void theHandheldPanelIsListedOnlyWithHandheldDaemon()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        // No hhd here (native tests never reach the host's): the list goes from General Controls to Keyboard.
        auto *window = visualItem(scene.view.contentItem(), "control-panels-window");
        QVERIFY(window);
        QStringList ids;
        QTRY_VERIFY([&] {
            ids.clear();
            for (const auto &entry : window->property("entries").toList()) ids << entry.toMap().value("id").toString();
            return ids.contains("general");
        }());
        QVERIFY2(!ids.contains("handheld"), qPrintable(ids.join(' ')));
        QCOMPARE(ids.indexOf("keyboard"), ids.indexOf("general") + 1);
    }
    void aPasswordBoxKeepsTheControlPanelThatAskedBeneathIt()
    {
        // Lily Hewitt, 2026-11-11: adding a fingerprint put up the password box, and the Fingerprints
        // window hid behind everything else. The window that asked now waits just beneath the box,
        // above other applications, and comes forward again when the box closes, unless another
        // application was brought forward meanwhile. The polkit agent is a copy of the probe.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QTemporaryDir agentDirectory;
        const auto agent = agentDirectory.filePath("fake-polkit-agent");
        QVERIFY(QFile::copy(QCoreApplication::applicationDirPath() + "/native-probe", agent));
        QVERIFY(QFile::setPermissions(agent, QFile::ReadOwner | QFile::ExeOwner));
        manager.setAuthenticationAgents({agent});
        // Each box sounds the alert once as it appears (Lily Hewitt, 2026-11-12: the Mac bing); with no
        // player here the alert is the menu-bar flash.
        auto *sounds = qobject_cast<AlertSounds *>(manager.alertSounds());
        QVERIFY(sounds);
        QSignalSpy flashed(sounds, &AlertSounds::flash), played(sounds, &AlertSounds::played);
        const auto alerts = [&] { return flashed.count() + played.count(); };
        QList<QProcess *> processes;
        const auto stop = qScopeGuard([&] {
            for (auto *process : processes)
                if (process->state() != QProcess::NotRunning) { process->kill(); process->waitForFinished(3000); }
        });
        const auto run = [&](const QString &program, const QString &label)
        {
            auto *process = new QProcess(&scene.view);
            processes << process;
            process->setProcessEnvironment(scene.childEnvironment());
            process->start(program, {label});
            return process;
        };
        run(QCoreApplication::applicationDirPath() + "/native-probe", "Behind");
        QTRY_VERIFY(first(manager, "Native Probe Behind").value("active").toBool());
        QVERIFY(!first(manager, "Native Probe Behind").value("authentication").toBool());
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(), "dispatchShellCommand",
            Q_ARG(QVariant, QVariant("fingerprints")), Q_ARG(QVariant, QVariant(0))));
        auto *panels = visualItem(scene.view.contentItem(), "control-panels-window");
        QVERIFY(panels);
        QTRY_VERIFY(panels->isVisible() && panels->hasActiveFocus() && manager.desktopActive());
        const auto passwordBox = [&](const QString &label, bool switchAway)
        {
            const int before = alerts();
            auto *box = run(agent, label);
            const auto title = "Native Probe " + label;
            QTRY_VERIFY(first(manager, title).value("active").toBool());
            QVERIFY(first(manager, title).value("authentication").toBool());
            QTRY_COMPARE(alerts(), before + 1);
            QTRY_COMPARE(manager.authenticationLayer(), first(manager, title).value("layer").toInt());
            // Beneath the box, above the other application.
            QTRY_COMPARE(panels->z(), manager.authenticationLayer() - 0.5);
            QVERIFY(panels->z() > first(manager, "Native Probe Behind").value("layer").toInt());
            QVERIFY(panels->isVisible());
            // The agent is an application of the session, but the application menu and Command-Tab
            // list it only while its box is in front (Lily Hewitt, 2026-11-11).
            const auto listedAgents = [&] {
                QVariant listed;
                QMetaObject::invokeMethod(scene.view.rootObject(), "applicationsByName", Q_RETURN_ARG(QVariant, listed));
                int agents = 0;
                for (const auto &application : listed.toList()) agents += application.toMap().value("agent").toBool();
                return agents;
            };
            QVERIFY(std::any_of(manager.applications().cbegin(), manager.applications().cend(),
                                [](const QVariant &a) { return a.toMap().value("agent").toBool(); }));
            QCOMPARE(listedAgents(), 1);
            if (switchAway)
            {
                manager.activate(first(manager, "Native Probe Behind").value("id").toULongLong());
                QTRY_VERIFY(first(manager, "Native Probe Behind").value("active").toBool());
                QTRY_COMPARE(panels->z(), 0.75); // Behind, as for any other application coming forward.
                QCOMPARE(listedAgents(), 0);
            }
            QDBusInterface("org.frankenstein.NativeProbe" + label, "/Probe", "org.frankenstein.NativeProbe").call("Finish");
            QTRY_COMPARE(box->state(), QProcess::NotRunning);
            QTRY_VERIFY(first(manager, title).isEmpty());
            QTRY_COMPARE(manager.authenticationLayer(), 0);
            QCOMPARE(alerts(), before + 1); // Not again while it showed, nor as it closed.
        };
        passwordBox("Password", false);
        // The box closed: the panel is in front with the keyboard again.
        QTRY_VERIFY(panels->hasActiveFocus() && manager.desktopActive());
        QTRY_VERIFY(panels->z() >= 3990);
        QVERIFY(capture(scene.view, "password-box-closed-panel-in-front.png"));
        // Brought forward meanwhile, the other application keeps the front.
        passwordBox("PasswordAgain", true);
        QTest::qWait(500);
        QVERIFY(first(manager, "Native Probe Behind").value("active").toBool());
        QVERIFY(!manager.desktopActive());
        QCOMPARE(panels->z(), 0.75);
    }
    void fixedSizeWindowsTooBigForTheScreenAreShownFullScreen()
    {
        // Lily Hewitt, 2026-10-22 (Daggerfall Unity's launcher): a window whose client fixed its size too
        // big to show framed below the menu bar is full screen, and stays so if the client asks to
        // leave; a fixed window that fits is framed as before.
        NativeScene scene;
        QVERIFY(scene.show());
        const auto run = [&](const QString &label, const QStringList &extra)
        {
            auto *probe = new QProcess(&scene.view);
            probe->setProcessEnvironment(scene.childEnvironment());
            probe->start(QCoreApplication::applicationDirPath() + "/native-probe", QStringList{label} + extra);
            return probe;
        };
        const auto stop = [](QProcess *probe) { if (probe->state() != QProcess::NotRunning) { probe->kill(); probe->waitForFinished(3000); } };
        auto *oversized = run("Oversized", {"--fixed=1120x760"});
        const auto cleanupOversized = qScopeGuard([&] { stop(oversized); });
        QTRY_VERIFY(first(*scene.manager, "Native Probe Oversized").value("fullScreen").toBool());
        QDBusInterface big("org.frankenstein.NativeProbeOversized", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(big.isValid());
        QTRY_COMPARE(QDBusReply<int>(big.call("Height")).value(), 760);
        big.call("Finish");
        auto *fits = run("Fits", {"--fixed=600x400"});
        const auto cleanupFits = qScopeGuard([&] { stop(fits); });
        QTRY_VERIFY(!first(*scene.manager, "Native Probe Fits").isEmpty());
        QTest::qWait(500);
        QVERIFY(!first(*scene.manager, "Native Probe Fits").value("fullScreen").toBool());
        QVERIFY(first(*scene.manager, "Native Probe Fits").value("serverDecorated").toBool());
        QDBusInterface("org.frankenstein.NativeProbeFits", "/Probe", "org.frankenstein.NativeProbe").call("Finish");
        auto *leaving = run("Leaving", {"--fixed=1120x760", "--start-fullscreen", "--leave-fullscreen-after=800"});
        const auto cleanupLeaving = qScopeGuard([&] { stop(leaving); });
        QTRY_VERIFY(first(*scene.manager, "Native Probe Leaving").value("fullScreen").toBool());
        QTest::qWait(1500);
        QVERIFY(first(*scene.manager, "Native Probe Leaving").value("fullScreen").toBool());
        QVERIFY(capture(scene.view, "oversized-fixed-window.png"));
        QDBusInterface("org.frankenstein.NativeProbeLeaving", "/Probe", "org.frankenstein.NativeProbe").call("Finish");
    }
    void lateActivationRequestsDoNotCoverANewerWindow()
    {
        // Lily Hewitt, 2026-10-22: Firefox's second download window opened behind everything. Closing the
        // first, Firefox asked to bring its main window back; that request arrived after the next
        // window had come forward, and covered it. A request now counts only while the keyboard
        // focus it was made under lasts.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        LineProcess probe;
        probe.process.setProcessEnvironment(scene.childEnvironment());
        probe.process.start(QCoreApplication::applicationDirPath() + "/activation-probe", {});
        QVERIFY(probe.process.waitForStarted());
        QVERIFY(!probe.next("ready").isEmpty());
        QTRY_VERIFY(!first(manager, "Activation Probe A").isEmpty() && !first(manager, "Activation Probe B").isEmpty());
        const auto a = first(manager, "Activation Probe A").value("id").toULongLong();
        const auto active = [&](const char *title) { return first(manager, title).value("active").toBool(); };
        const auto token = [&](const char *window)
        {
            probe.process.write(QByteArray("token ") + window + "\n");
            return probe.next("token").section(' ', 1);
        };
        const auto activate = [&](const char *window, const QString &value)
        {
            probe.process.write(QByteArray("activate ") + window + " " + value.toLatin1() + "\n");
            return !probe.next("sent").isEmpty();
        };
        // Asked and used while the focus is unchanged: B comes forward.
        manager.activate(a);
        QTRY_VERIFY(active("Activation Probe A"));
        QTest::qWait(200);
        const auto prompt = token("A");
        QVERIFY(prompt.size() >= 32);
        QVERIFY(activate("B", prompt));
        QTRY_VERIFY(active("Activation Probe B"));
        // Asked while B had the focus, used after A came forward: A stays in front.
        QTest::qWait(200);
        const auto late = token("B");
        manager.activate(a);
        QTRY_VERIFY(active("Activation Probe A"));
        QTest::qWait(200);
        QVERIFY(activate("B", late));
        QTest::qWait(500);
        QVERIFY(active("Activation Probe A"));
        QVERIFY(!active("Activation Probe B"));
        probe.process.write("quit\n");
        QVERIFY(probe.process.waitForFinished(3000));
    }
    void windowsSizedForAMonitorThatLeftShrinkToTheOneThatRemains()
    {
        // Lily Hewitt, 2026-10-22: a window made big on the external monitor, unplugged, could not be
        // resized: its resize box was off the built-in display. It now shrinks to fit there.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        const auto both = DisplayLayout::create({{"HEADLESS-1", {0, 0, 1120, 760}, 1, "normal"},
                                                 {"EXTERNAL-1", {1120, 0, 1920, 1080}, 1, "normal"}},
                                                "HEADLESS-1", DisplayLayout::Mode::Extend);
        const auto laptop = DisplayLayout::create({{"HEADLESS-1", {0, 0, 1120, 760}, 1, "normal"}}, "HEADLESS-1",
                                                  DisplayLayout::Mode::Extend);
        QVERIFY(both && laptop);
        manager.setDisplayLayout(*both);
        QProcess probe;
        probe.setProcessEnvironment(scene.childEnvironment());
        const auto cleanup = qScopeGuard([&] { if (probe.state() != QProcess::NotRunning) { probe.kill(); probe.waitForFinished(3000); } });
        probe.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Big"});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native Probe Big").isEmpty(), 10000);
        const auto id = first(manager, "Native Probe Big").value("id").toULongLong();
        QDBusInterface api("org.frankenstein.NativeProbeBig", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(api.isValid());
        manager.moveWindow(id, 1200, 60);
        manager.resizeWindow(id, 1700, 950);
        QTRY_COMPARE(first(manager, "Native Probe Big").value("width").toInt(), 1700);
        QTRY_COMPARE(first(manager, "Native Probe Big").value("x").toInt(), 1200);

        manager.setDisplayLayout(*laptop);
        const auto window = [&] { return first(manager, "Native Probe Big"); };
        QTRY_VERIFY(window().value("width").toInt() <= 1120 - 12 && window().value("height").toInt() <= 760 - 60);
        QTRY_COMPARE(QDBusReply<int>(api.call("Width")).value(), window().value("width").toInt());
        // The whole frame (the position is its corner), title bar and resize box, is on the built-in display.
        const QRect frame(window().value("x").toInt(), window().value("y").toInt(),
                          window().value("width").toInt() + 6, window().value("height").toInt() + 27);
        QVERIFY2(QRect(0, 20, 1120, 760 - 20).contains(frame),
                 qPrintable(QString("frame %1,%2 %3x%4").arg(frame.x()).arg(frame.y()).arg(frame.width()).arg(frame.height())));
        QVERIFY(capture(scene.view, "unplugged-monitor-window.png"));
        api.call("Finish");
    }
    void wineConfigurationUsesOnlyADisposablePrefix()
    {
        if (X11Bridge::helperPath().isEmpty()) QSKIP("This build explicitly disables X11 support.");
        if (!QFileInfo::exists("/usr/bin/winecfg")) QSKIP("Wine is not installed.");
        NativeScene scene;
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(scene.x11.ready(),10000);
        auto environment=scene.childEnvironment();
        environment.insert("WINEPREFIX",scene.files.path()+"/wine-prefix");
        environment.insert("WINEARCH","win64");
        environment.insert("WINEDEBUG","-all");
        // Force the path under test, and suppress optional Wine Mono/Gecko
        // installers and desktop-association helpers. No user prefix or game.
        environment.insert("WINEDLLOVERRIDES","winewayland.drv=d;mscoree,mshtml,winemenubuilder.exe=");
        environment.insert("HOME",scene.files.path()+"/wine-home");
        QVERIFY(QDir().mkpath(environment.value("HOME")));
        QProcess wine;
        const auto cleanup=qScopeGuard([&]{
            QProcess server;
            server.setProcessEnvironment(environment); // -k addresses ONLY this prefix.
            server.start("/usr/bin/wineserver",{"-k"});
            server.waitForFinished(3000);
            if(wine.state()!=QProcess::NotRunning){wine.kill();wine.waitForFinished(3000);}
        });
        wine.setProcessEnvironment(environment);
        wine.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/winecfg-stderr.txt");
        wine.setStandardOutputFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/winecfg-stdout.txt");
        wine.start("/usr/bin/winecfg");
        QVERIFY(wine.waitForStarted());
        // A new prefix is bootstrapped (wineboot) before winecfg maps: 20.9 s in the 2026-10-22
        // daily-batch gate. This waits on Wine, not on the desktop.
        QTRY_VERIFY_WITH_TIMEOUT(!first(*scene.manager,"Wine configuration").isEmpty(),40000);
        const auto window=first(*scene.manager,"Wine configuration");
        QVERIFY(window.value("serverDecorated").toBool());
        const auto id=window.value("id").toULongLong();
        scene.manager->moveWindow(id,170,90);
        scene.manager->activate(id);
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-x11-winecfg.png"));
        // Close normally, not by killing Wine: the WM_DELETE path must work.
        scene.manager->closeWindow(id);
        QTRY_VERIFY_WITH_TIMEOUT(first(*scene.manager,"Wine configuration").isEmpty(),5000);
        QTRY_COMPARE_WITH_TIMEOUT(wine.state(),QProcess::NotRunning,5000);
        QCOMPARE(wine.exitCode(),0);
        // The registry is flushed lazily by wineserver; prefix creation and the
        // real UI/normal-close checks above do not depend on that timer.
        QVERIFY(QFileInfo(environment.value("WINEPREFIX")+"/drive_c/windows").isDir());
    }
    void ymirFitsTheDesktopWithADisposableProfile()
    {
        if (!QFileInfo::exists("/usr/bin/ymir-sdl3")) QSKIP("Ymir is not installed.");
        NativeScene scene;
        QVERIFY(scene.show());
        // Disposable profile in Ymir v0.3.3's current schema: without
        // ConfigVersion the file is read as an old schema and these choices do not
        // apply. No IPL/BIOS, disc, save or user profile is read or written.
        const auto profile=scene.files.path()+"/ymir";
        QVERIFY(QDir().mkpath(profile+"/state/updates"));
        QFile settings(profile+"/Ymir.toml");
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write("ConfigVersion = 5\n\n[GUI]\nOverrideUIScale = true\nUIScale = 1.0\n"
                       "RememberWindowGeometry = false\n\n[General]\nCheckForUpdates = false\n");
        settings.close();
        QFile onboarded(profile+"/state/updates/.onboarded");
        QVERIFY(onboarded.open(QIODevice::WriteOnly));
        onboarded.close();
        QProcess emulator;
        auto environment=scene.childEnvironment();
        configureKnownEmulatorEnvironment("/usr/bin/ymir-sdl3",environment); // As the desktop launches it.
        QCOMPARE(environment.value("SDL_VIDEODRIVER"),QString("wayland"));
        if (qEnvironmentVariableIsSet("FRANKENSTEIN_YMIR_RENDERER")) // Recorded comparisons only.
            environment.insert("SDL_RENDER_DRIVER",qEnvironmentVariable("FRANKENSTEIN_YMIR_RENDERER"));
        environment.insert("SDL_AUDIO_DRIVER","dummy"); // Fixture only: never the user's audio.
        environment.insert("SDL_LOGGING","render=verbose"); // Records the renderer SDL created.
        emulator.setProcessEnvironment(environment);
        emulator.setStandardOutputFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/ymir-stdout.txt");
        emulator.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/ymir-stderr.txt");
        const auto cleanup=qScopeGuard([&]{
            if(emulator.state()!=QProcess::NotRunning){emulator.kill();emulator.waitForFinished(3000);}
        });
        const auto failureCapture=qScopeGuard([&]{
            if(QTest::currentTestFailed()) capture(scene.view,"native-ymir-failure.png");
        });
        emulator.start("/usr/bin/ymir-sdl3",{"--profile",profile,"--paused"});
        QVERIFY(emulator.waitForStarted());
        qulonglong id=0;
        QVERIFY2(QTest::qWaitFor([&]{
            for(const auto &value:scene.manager->snapshot().value("windows").toList()) {
                const auto item=value.toMap();
                if(item.value("title").toString().startsWith("Ymir")) {id=item.value("id").toULongLong();return true;}
            }
            return false;
        },8000),"Ymir did not present a native window.");
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client && client->surface());
        auto *xdg=qobject_cast<QWaylandXdgSurface *>(client->shellSurface());
        QVERIFY(xdg);
        auto *surface=client->surface();
        // The fixed-color locator below expects idle buttons. The headless
        // pointer is shared across test scenes: do not inherit a hover over OK.
        QTest::mouseMove(&scene.view,QPoint(scene.view.width()/2,10));
        QTest::qWait(600); // Observation window for evidence only; nothing below retries.
        qInfo()<<"Ymir window geometry"<<xdg->windowGeometry()<<"buffer"<<surface->bufferSize()
               <<"buffer scale"<<surface->bufferScale()<<"destination"<<surface->destinationSize()
               <<"desktop"<<scene.view.size()<<"ratio"<<scene.view.devicePixelRatio();
        // Ymir chose its own size for the desktop it was told about: the
        // compositor did not have to shrink it, so its centred Welcome dialog is
        // laid out inside the window it presents.
        const auto chosen=xdg->windowGeometry().size();
        QVERIFY2(chosen.width()<=scene.view.width()-12 && chosen.height()<=scene.view.height()-60,
                 "Ymir sized itself beyond the desktop it was told about.");
        QCOMPARE(surface->destinationSize(),chosen);
        QVERIFY(capture(scene.view,"native-ymir-interface.png"));
        QWaylandSurfaceGrabber grabber(surface);
        const auto grab=[&] {
            QImage raw;
            const auto ok=QObject::connect(&grabber,&QWaylandSurfaceGrabber::success,&grabber,[&](const QImage &image){raw=image;});
            grabber.grab();
            if (!QTest::qWaitFor([&]{return !raw.isNull();},2000)) qWarning("Ymir buffer grab timed out.");
            QObject::disconnect(ok);
            return raw.convertToFormat(QImage::Format_RGB32);
        };
        // Ymir's dialog buttons: the rightmost button of the lowest button row of
        // the Welcome dialog is OK. Locate it in the client's own buffer.
        const QColor button(0x23,0x36,0x70);
        const auto isButton=[&](QRgb pixel) {
            return qAbs(qRed(pixel)-button.red())<6 && qAbs(qGreen(pixel)-button.green())<6 &&
                   qAbs(qBlue(pixel)-button.blue())<6;
        };
        const auto lowestButton=[&](const QImage &image) -> QRect {
            for (int y=image.height()-1; y>=0; --y) {
                int run=0, end=-1;
                for (int x=0; x<image.width(); ++x) {
                    run=isButton(image.pixel(x,y)) ? run+1 : 0;
                    if (run>=24) end=x;
                }
                if (end<0) continue;
                int left=end;
                while (left>0 && isButton(image.pixel(left-1,y))) --left;
                // Measure height beside the label, not through its glyphs.
                int top=y;
                const int edge=qMin(left+3,end);
                while (top>0 && isButton(image.pixel(edge,top-1))) --top;
                return QRect(QPoint(left,top),QPoint(end,y));
            }
            return {};
        };
        const auto welcome=grab();
        QVERIFY(welcome.save(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/ymir-raw-buffer.png"));
        const auto ok=lowestButton(welcome);
        QVERIFY2(ok.isValid() && ok.width()>=40 && ok.height()>=12,"The Welcome dialog's OK button was not found.");
        const auto unitsPerPixel=double(surface->destinationSize().width())/welcome.width();
        const auto target=client->mapToScene(client->mapFromSurface(QPointF(ok.center())*unitsPerPixel)).toPoint();
        scene.manager->activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QTest::mouseMove(&scene.view,target);
        QTest::qWait(80);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},target);
        QVERIFY2(QTest::qWaitFor([&]{return !lowestButton(grab()).isValid();},4000),
                 "Clicking OK did not dismiss Ymir's Welcome dialog.");
        QVERIFY(capture(scene.view,"native-ymir-dismissed.png"));
        // Ymir's own Alt+Return asks the desktop for full screen and back,
        // typed at a person's pace: Ymir toggles while its window reconfigures.
        const auto altReturn=[&] {
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Alt,Qt::AltModifier,56);
            QTest::qWait(40);
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Return,Qt::AltModifier,28);
            QTest::qWait(60);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Return,Qt::AltModifier,28);
            QTest::qWait(40);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Alt,Qt::NoModifier,56);
        };
        altReturn();
        QTRY_VERIFY_WITH_TIMEOUT(xdg->toplevel()->fullscreen(),4000);
        QTRY_COMPARE(xdg->windowGeometry().size(),scene.view.size());
        QTRY_COMPARE(client->mapToScene(QPointF(0,0)),QPointF(0,0));
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-ymir-fullscreen.png"));
        altReturn();
        QTRY_VERIFY_WITH_TIMEOUT(!xdg->toplevel()->fullscreen(),4000);
        QTRY_COMPARE(xdg->windowGeometry().size(),chosen);
        // Ymir's own F10 hotkey opens its Settings window (keyboard path).
        const auto before=grab();
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_F10,{},68);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_F10,{},68);
        const auto changed=[&] {
            const auto now=grab();
            if (now.size()!=before.size()) return true;
            int different=0;
            for (int y=0; y<now.height(); y+=4)
                for (int x=0; x<now.width(); x+=4)
                    different+=now.pixel(x,y)!=before.pixel(x,y);
            return different>(now.width()/4)*(now.height()/4)/20;
        };
        QVERIFY2(QTest::qWaitFor(changed,4000),"F10 did not change Ymir's interface.");
        QTest::qWait(300);
        QVERIFY(capture(scene.view,"native-ymir-settings.png"));
        QVERIFY(grab().save(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/ymir-settings-raw.png"));
        scene.manager->closeWindow(id);
        QVERIFY(QTest::qWaitFor([&]{return emulator.state()==QProcess::NotRunning;},5000));
        QCOMPARE(emulator.exitCode(),0);
        const auto log=bytes(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/ymir-stderr.txt");
        const auto created=log.mid(log.lastIndexOf("Created renderer:")).split('\n').first();
        qInfo().noquote()<<"Ymir"<<QString::fromUtf8(created);
        QVERIFY2(created.startsWith("Created renderer:"),"SDL did not report Ymir's renderer.");
        // Ymir records the windows it created; Settings proves F10 reached it.
        const auto layout=bytes(profile+"/state/imgui.ini");
        qInfo().noquote()<<"Ymir window records:"<<QString::fromUtf8(layout).split('\n').filter("[Window]").join(" ");
        QVERIFY2(layout.contains("[Window][Settings"),"Ymir did not open its Settings window.");
        // The disposable choices survived Ymir's own read and save.
        const auto saved=bytes(profile+"/Ymir.toml");
        QVERIFY(saved.contains("ConfigVersion = 5"));
        QVERIFY(saved.contains("UIScale = 1.0"));
        QVERIFY(saved.contains("CheckForUpdates = false"));
    }
    void browserCanDownloadAnImageAndOpenSaveAs()
    {
        if (!QFileInfo::exists("/usr/lib/firefox/firefox"))
            QSKIP("This browser workflow needs the installed Firefox.");
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        const auto profile=scene.files.path()+"/profile";
        const auto downloads=scene.files.path()+"/Downloads";
        QVERIFY(QDir().mkpath(downloads));
        QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
        QFile prefs(profile+"/browsers/firefox/prefs.js");
        QVERIFY(prefs.open(QIODevice::WriteOnly));
        prefs.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                    "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                    "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                    "user_pref(\"extensions.enabledScopes\",1);\n"
                    "user_pref(\"extensions.autoDisableScopes\",15);\n"
                    "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n"
                    "user_pref(\"browser.download.folderList\",2);\n"
                    "user_pref(\"browser.download.useDownloadDir\",true);\n");
        prefs.write("user_pref(\"browser.download.dir\",\""+downloads.toUtf8()+"\");\n");
        prefs.write("user_pref(\"browser.download.lastDir\",\""+downloads.toUtf8()+"\");\n");
        prefs.close();
        QImage image(24,24,QImage::Format_RGB32);image.fill(QColor("#27a88a"));
        const auto picture=scene.files.path()+"/photo.png";
        QVERIFY(image.save(picture));
        QFile page(scene.files.path()+"/download.html");
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("<!doctype html><title>Loading Download Fixture</title>"
                   "<a href='photo.png' download='downloaded-photo.png' style='position:fixed;inset:0' "
                   "onclick=\"document.title='Download clicked'\">Download photo</a>"
                   "<script>addEventListener('load',()=>requestAnimationFrame(()=>{document.title='Download ready'}))</script>");
        page.close();
        // file:// links can navigate despite the download attribute. Exercise
        // the real HTTP download path on an owned loopback server instead.
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (auto *socket=server.nextPendingConnection()) {
                connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
                connect(socket,&QTcpSocket::readyRead,socket,[&,socket] {
                    auto request=socket->property("request").toByteArray()+socket->readAll();
                    socket->setProperty("request",request);
                    if (!request.contains("\r\n\r\n")) return;
                    const bool png=request.startsWith("GET /photo.png ");
                    const auto body=bytes(png ? picture : page.fileName());
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: "+QByteArray(png ? "image/png" : "text/html")+
                                  "\r\nContent-Length: "+QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
                    socket->disconnectFromHost();
                });
            }
        });
        frankenstein::applications::LaunchPlan plan;
        plan.program="/usr/lib/firefox/firefox";
        plan.arguments={"--new-window",QString("http://127.0.0.1:%1/download.html").arg(server.serverPort())};
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QVERIFY2(prepareStyledApplication(plan,profile,error),qPrintable(error));
        auto env=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
                   QString::fromUtf8(scene.compositor.socketName()),profile,
                   externalApplicationPlugins());
        env.insert("MOZ_GTK_TITLEBAR_DECORATION","client"); // Match the production launch path.
        env.insert("MOZ_LOG","Widget:5"); // Disposable fixture diagnostics only.
        silenceFixtureAudio(env,scene.files.path());
        for (const auto &name : {"config","cache","data"}) QVERIFY(QDir().mkpath(profile+"/"+name));
        QProcess browser;
        browser.setProcessEnvironment(env);
        browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/browser-save-stderr.txt");
        browser.setStandardOutputFile(QProcess::nullDevice());
        const auto closeBrowser=qScopeGuard([&] {
            if (browser.state()!=QProcess::NotRunning) {browser.kill();browser.waitForFinished(5000);}
        });
        const auto failureCapture=qScopeGuard([&] {
            if(QTest::currentTestFailed()) capture(scene.view,"native-browser-save-failure.png");
        });
        browser.start(plan.program,plan.arguments);
        QVERIFY(browser.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager,"Download ready — Mozilla Firefox").isEmpty(),15000);
        const auto window=first(manager,"Download ready — Mozilla Firefox");
        const auto id=window.value("id").toULongLong();
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        manager.moveWindow(id,130,80);
        manager.resizeWindow(id,800,500);
        const auto sizeReady=[&] {
            for(const auto &entry:manager.snapshot().value("windows").toList())
                if(entry.toMap().value("id").toULongLong()==id)
                    return entry.toMap().value("width").toInt()==800 && entry.toMap().value("height").toInt()==500;
            return false;
        };
        QTRY_VERIFY(sizeReady());
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(!scene.view.grabWindow().isNull());
        const auto point=client->mapToScene(client->mapFromSurface(QPointF(200,250))).toPoint();
        QTest::mouseMove(&scene.view,point);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
        QTRY_VERIFY(!first(manager,"Download clicked — Mozilla Firefox").isEmpty());
        const bool downloaded=QTest::qWaitFor([&]{return bytes(downloads+"/downloaded-photo.png")==bytes(picture);},5000);
        qInfo()<<"Fixture PNG download completed:"<<downloaded;
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier,29);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_S,Qt::ControlModifier,31);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_S,Qt::ControlModifier,31);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,Qt::NoModifier,29);
        const bool dialogOpened=QTest::qWaitFor([&]{return manager.rowCount()>1;},5000);
        qInfo()<<"Browser Save As opened:"<<dialogOpened;
        QVERIFY(capture(scene.view,"native-browser-save-dialog.png"));
        QVERIFY2(downloaded,"The browser did not save the fixture PNG into its configured download folder.");
        QVERIFY2(dialogOpened,"The browser did not open its Save As dialog.");
        // The chooser opening alone is insufficient evidence: accept a name,
        // then inspect the actual page written by Firefox.
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier,29);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_A,Qt::ControlModifier,30);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_A,Qt::ControlModifier,30);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,{},29);
        QVERIFY(typeAscii(&scene.view,"savedpage"));
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Return,{},28);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Return,{},28);
        QVERIFY2(QTest::qWaitFor([&]{return bytes(downloads+"/savedpage").contains("Download photo");},5000),
                 "Firefox's Save As did not write the selected page.");
        QTRY_COMPARE(manager.rowCount(),1);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier,29);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_S,Qt::ControlModifier,31);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_S,Qt::ControlModifier,31);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,{},29);
        QTRY_VERIFY(manager.rowCount()>1);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Escape,{},1);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Escape,{},1);
        QTRY_COMPARE(manager.rowCount(),1);
        manager.closeWindow(id);
        QTRY_COMPARE(browser.state(),QProcess::NotRunning);
    }
    void firefoxSavesScriptGeneratedDownloadsWithDefaultSettings()
    {
        if (!QFileInfo::exists("/usr/lib/firefox/firefox"))
            QSKIP("This browser workflow needs the installed Firefox.");
        scriptGeneratedSaves(false);
    }
    void chromiumSavesScriptGeneratedDownloadsAndPickerFiles()
    {
        if (!QFileInfo::exists("/usr/bin/chromium"))
            QSKIP("This browser workflow needs the installed Chromium.");
        scriptGeneratedSaves(true);
    }
    void firefoxContextMenuSavesImage()
    {
        if (!QFileInfo::exists("/usr/lib/firefox/firefox"))
            QSKIP("This browser workflow needs the installed Firefox.");
        contextMenuSaves(false);
    }
    void firefoxUploadPickerStaysAboveItsParentAndCanBeCancelled()
    {
        if (!QFileInfo::exists("/usr/lib/firefox/firefox"))
            QSKIP("This browser workflow needs the installed Firefox.");
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        const auto profile=scene.files.path()+"/upload-profile";
        const auto home=scene.files.path()+"/home";
        QVERIFY(QDir().mkpath(home));
        QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
        QFile preferences(profile+"/browsers/firefox/prefs.js");
        QVERIFY(preferences.open(QIODevice::WriteOnly));
        preferences.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                          "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                          "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                          "user_pref(\"extensions.enabledScopes\",1);\n"
                          "user_pref(\"extensions.autoDisableScopes\",15);\n"
                          "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n");
        preferences.close();
        QFile page(home+"/upload.html");
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("<!doctype html><title>Upload fixture loading</title>"
                   "<button style='position:fixed;inset:0' onclick='file.click()'>Choose file</button>"
                   "<input id=file type=file hidden>"
                   "<script>file.addEventListener('cancel',()=>document.title='Upload cancelled');"
                   "file.addEventListener('change',async()=>document.title='Upload selected '+await file.files[0].text());"
                   "addEventListener('load',()=>requestAnimationFrame(()=>document.title='Upload fixture ready'));</script>");
        page.close();
        QFile document(home+"/owned-proof.txt");
        QVERIFY(document.open(QIODevice::WriteOnly));
        document.write("owned-upload-fixture");
        document.close();
        frankenstein::applications::LaunchPlan plan;
        plan.program="/usr/lib/firefox/firefox";
        plan.arguments={"--new-window",QUrl::fromLocalFile(page.fileName()).toString()};
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QVERIFY2(prepareStyledApplication(plan,profile,error),qPrintable(error));
        auto environment=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
                          QString::fromUtf8(scene.compositor.socketName()),profile,externalApplicationPlugins());
        environment.insert("HOME",home);
        environment.insert("MOZ_GTK_TITLEBAR_DECORATION","client");
        silenceFixtureAudio(environment,scene.files.path());
        QProcess browser;
        browser.setProcessEnvironment(environment);
        browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/firefox-upload.txt");
        const auto stop=qScopeGuard([&]{if(browser.state()!=QProcess::NotRunning){browser.kill();browser.waitForFinished(5000);}});
        WireTrace wire(scene.compositor);
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed()){
            capture(scene.view,"firefox-upload-failed.png");wire.print();
        }});
        browser.start(plan.program,plan.arguments);
        QVERIFY(browser.waitForStarted());
        const auto withTitle=[&](const QString &prefix) {
            for(const auto &entry:manager.snapshot().value("windows").toList())
                if(entry.toMap().value("title").toString().startsWith(prefix))return entry.toMap();
            return QVariantMap{};
        };
        QVERIFY2(QTest::qWaitFor([&]{return !withTitle("Upload fixture ready").isEmpty();},20000),
                 qPrintable(QJsonDocument::fromVariant(manager.snapshot()).toJson()));
        const auto id=withTitle("Upload fixture ready").value("id").toULongLong();
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        manager.moveWindow(id,130,80);
        manager.resizeWindow(id,800,500);
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        QTest::qWait(400);
        const auto picker=[&]{
            for(const auto &entry:manager.snapshot().value("windows").toList()) {
                const auto w=entry.toMap();
                if(w.value("id").toULongLong()!=id && w.value("title").toString().contains("File Upload"))
                    return w;
            }
            return QVariantMap{};
        };
        for(int round=0;round<3;++round) {
            const auto point=client->mapToScene(client->mapFromSurface(QPointF(240,260))).toPoint();
            QTest::mouseMove(&scene.view,point);QTest::qWait(60);
            QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
            QTRY_VERIFY_WITH_TIMEOUT(!picker().isEmpty(),8000);
            qInfo()<<"Upload picker state:"<<picker();
            const auto pickerId=picker().value("id").toULongLong();
            auto *item=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(pickerId)));
            QVERIFY(item);
            auto *xdg=qobject_cast<QWaylandXdgSurface *>(item->shellSurface());
            QVERIFY(xdg);
            qInfo()<<"Upload parent:"<<xdg->toplevel()->parentToplevel()<<"modal:"<<xdg->toplevel()->isModal();
            manager.activateDesktop();
            manager.activate(id);
            QVERIFY2(QTest::qWaitFor([&]{return picker().value("active").toBool();},3000),
                     "Activating Firefox left its modal upload picker behind the blocked parent.");
            QVERIFY2(picker().value("modal").toBool(),"Firefox's upload picker was not represented as modal.");
            QTRY_VERIFY(item->hasActiveFocus());
            if(round<2) {
                nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Escape,{},1);
                nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Escape,{},1);
            } else {
                nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Control,Qt::ControlModifier,29);
                nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_L,Qt::ControlModifier,38);
                nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_L,Qt::ControlModifier,38);
                nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Control,{},29);
                QVERIFY(typeAscii(&scene.view,document.fileName().toLatin1()));
                nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Return,{},28);
                nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Return,{},28);
            }
            QTRY_VERIFY_WITH_TIMEOUT(picker().isEmpty(),5000);
            QTRY_VERIFY_WITH_TIMEOUT(!withTitle(round<2 ? "Upload cancelled" : "Upload selected owned-upload-fixture").isEmpty(),5000);
            QCOMPARE(browser.state(),QProcess::Running);
            QTRY_VERIFY(client->hasActiveFocus());
        }
        QVERIFY(capture(scene.view,"firefox-upload-cancelled-twice.png"));
        manager.closeWindow(id);
        QTRY_COMPARE_WITH_TIMEOUT(browser.state(),QProcess::NotRunning,10000);
    }
    void gtkModalityCanChangeAfterMappingAndEndsWithItsClient()
    {
#ifndef FRANKENSTEIN_GTK_PROBES
        QSKIP("Requires the owned GTK probes.");
#else
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess probe;
        auto environment=scene.childEnvironment();
        environment.insert("FRANKENSTEIN_GTK_DECORATED","1");
        environment.insert("GTK_CSD","0");
        // Match the production backend without leaving dconf/user in the shared
        // private runtime. Settings belong to this scene's isolated config home.
        environment.insert("GSETTINGS_BACKEND","keyfile");
        probe.setProcessEnvironment(environment);
        const auto stop=qScopeGuard([&]{if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(3000);}});
        probe.start(QCoreApplication::applicationDirPath()+"/gtk-appearance-probe3",{});
        QVERIFY(probe.waitForStarted());
        QTRY_VERIFY(!first(manager,"GTK 3 Platinum Probe").isEmpty());
        const auto id=first(manager,"GTK 3 Platinum Probe").value("id").toULongLong();
        const auto state=[&]{return first(manager,"GTK 3 Platinum Probe");};
        QDBusInterface api("org.frankenstein.GtkProbe3","/Probe","org.frankenstein.GtkProbe");
        QTRY_VERIFY(api.isValid());
        QVERIFY(!state().value("modal").toBool());
        QVERIFY(api.call("SetModal",true).type()!=QDBusMessage::ErrorMessage);
        QTRY_VERIFY(state().value("modal").toBool());
        QVERIFY(!state().value("hasCloseBox").toBool());
        manager.shade(id);
        QVERIFY(!state().value("collapsed").toBool());
        QVERIFY(api.call("SetModal",false).type()!=QDBusMessage::ErrorMessage);
        QTRY_VERIFY(!state().value("modal").toBool());
        qInfo()<<"GTK after leaving modal state:"<<state();
        QVERIFY(state().value("canZoom").toBool());
        if(state().value("serverDecorated").toBool()) {
            manager.shade(id);
            QTRY_VERIFY(state().value("collapsed").toBool());
            manager.shade(id);
            QTRY_VERIFY(!state().value("collapsed").toBool());
        }
        QVERIFY(api.call("SetModal",true).type()!=QDBusMessage::ErrorMessage);
        QTRY_VERIFY(state().value("modal").toBool());
        api.call("Finish");
        QTRY_COMPARE(probe.state(),QProcess::NotRunning);
        QTRY_VERIFY(state().isEmpty());
        QVERIFY(manager.activateDesktop());
#endif
    }
    void chromiumContextMenuSavesImage()
    {
        if (!QFileInfo::exists("/usr/bin/chromium"))
            QSKIP("This browser workflow needs the installed Chromium.");
        contextMenuSaves(true);
    }
    void applicationSwitcherSwitchesBetweenRealApplications()
    {
        // The palette torn off the Application menu: a row for each application; a click brings
        // that application forward, the Finder's row the desktop.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *settings = qobject_cast<AppearanceSettings *>(manager.appearance());
        QVERIFY(settings);
        const auto restore = qScopeGuard([&] { settings->setSwitcher(false, 0, 0); });
        QVERIFY(settings->setSwitcher(true, 700, 300));
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Switcher"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Switcher").isEmpty());
        QTRY_VERIFY(!manager.desktopActive());
        auto *palette = visualItem(scene.view.contentItem(), "application-switcher");
        QVERIFY(palette && palette->isVisible());
        const auto clickRow = [&](const QString &name) {
            for (int attempt = 0; attempt < 100; ++attempt) {
                auto *row = visualItem(scene.view.contentItem(), "application-switcher-" + name);
                if (row && row->isVisible() && row->width() > 0) {
                    QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                                      row->mapToScene(QPointF(row->width() / 2, row->height() / 2)).toPoint());
                    return true;
                }
                QTest::qWait(30);
            }
            return false;
        };
        const auto probeName = manager.activeApplication();
        QVERIFY(probeName != "Finder");
        QVERIFY(clickRow("Finder"));
        QTRY_VERIFY(manager.desktopActive());
        QVERIFY(clickRow(probeName));
        QTRY_VERIFY(!manager.desktopActive());
        QTRY_COMPARE(manager.activeApplication(), probeName);
        QVERIFY(capture(scene.view, "native-application-switcher.png"));
        // Drag a row to reorder the list (Rocky, update 57): the lower row moves above the other,
        // switches nothing, and the order is saved by app ID.
        const auto restoreOrder = qScopeGuard([&] { settings->setSwitcherOrder({}); });
        // The rows are made again when the order changes: look each up by name every time.
        const auto rowTop = [&](const QString &name) {
            auto *row = visualItem(scene.view.contentItem(), "application-switcher-" + name);
            return row ? row->mapToScene({0, 0}).y() : -1.0;
        };
        const auto rowPoint = [&](const QString &name, qreal y) {
            auto *row = visualItem(scene.view.contentItem(), "application-switcher-" + name);
            return row->mapToScene(QPointF(row->width() / 2, y < 0 ? row->height() / 2 : y)).toPoint();
        };
        QVERIFY(rowTop("Finder") >= 0 && rowTop(probeName) >= 0);
        const bool finderFirst = rowTop("Finder") < rowTop(probeName);
        const QString upper = finderFirst ? "Finder" : probeName, lower = finderFirst ? probeName : "Finder";
        const auto from = rowPoint(lower, -1), to = rowPoint(upper, 2);
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, from);
        for (int step = 1; step <= 8; ++step)
        {
            QTest::mouseMove(&scene.view, from + (to - from) * step / 8);
            QTest::qWait(16);
        }
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, to);
        QTRY_VERIFY(rowTop(lower) >= 0 && rowTop(upper) >= 0 && rowTop(lower) < rowTop(upper));
        const auto order = settings->switcherOrder();
        const auto finderAt = order.indexOf("app:org.frankenstein.Finder");
        QVERIFY2(finderAt >= 0, qPrintable(order.join(' ')));
        QCOMPARE(finderAt == 0, !finderFirst);
        QCOMPARE(manager.activeApplication(), probeName); // a drag is not a click
        QDBusInterface probe("org.frankenstein.NativeProbeSwitcher", "/Probe", "org.frankenstein.NativeProbe");
        if (probe.isValid())
            probe.asyncCall("Finish");
    }
    void desktopIconsHideBehindApplicationsWhenGeneralControlsSaysSo()
    {
        // General Controls ▸ Show Desktop when in background, off: the desktop's icons go while an
        // application is in front and come back with the Finder (9.2.2).
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *settings = qobject_cast<AppearanceSettings *>(manager.appearance());
        QVERIFY(settings);
        const auto restore = qScopeGuard([&] { settings->setGeneralOption("showDesktop", true); });
        QVERIFY(settings->setGeneralOption("showDesktop", false));
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Background"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        auto *trash = visualItem(scene.view.contentItem(), "desktop-entry-Trash");
        QVERIFY(trash);
        QTRY_VERIFY(!first(manager, "Native Probe Background").isEmpty());
        QTRY_VERIFY(!manager.desktopActive());
        QTRY_VERIFY(!trash->isVisible());
        QVERIFY(manager.activateDesktop());
        QTRY_VERIFY(trash->isVisible());
        // With the setting on, they stay while the application is in front.
        QVERIFY(settings->setGeneralOption("showDesktop", true));
        const auto id = first(manager, "Native Probe Background").value("id").toULongLong();
        manager.activate(id);
        QTRY_VERIFY(!manager.desktopActive());
        QVERIFY(trash->isVisible());
        QDBusInterface probe("org.frankenstein.NativeProbeBackground", "/Probe", "org.frankenstein.NativeProbe");
        if (probe.isValid())
            probe.asyncCall("Finish");
    }
    void screenshotKeysWorkWhileAnApplicationHasTheKeyboard()
    {
        // Lily Hewitt, 2026-11-02: the screenshot keys did nothing in daily use, where an application
        // (Firefox, Konsole) has the keyboard; the gate pressed them only on the desktop.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Shots"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Shots").isEmpty());
        const auto id = first(manager, "Native Probe Shots").value("id").toULongLong();
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QDBusInterface probe("org.frankenstein.NativeProbeShots", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        const auto pictureOnClipboard = [] {
            const auto *data = QGuiApplication::clipboard()->mimeData();
            return data && data->hasFormat("image/png") ? QImage::fromData(data->data("image/png"), "PNG") : QImage();
        };
        // An earlier test's picture may still be on the clipboard.
        QGuiApplication::clipboard()->clear();
        QTRY_VERIFY(pictureOnClipboard().isNull());
        commandShiftKey(&scene.view, Qt::Key_NumberSign, 4);
        QTRY_VERIFY_WITH_TIMEOUT(!pictureOnClipboard().isNull(), 3000);
        QCOMPARE(pictureOnClipboard().size(), scene.view.size() * scene.view.devicePixelRatio());
        // The application received nothing, and still has the keyboard.
        QCOMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString());
        QVERIFY(client->hasActiveFocus());
        auto *area = scene.view.rootObject()->findChild<QQuickItem *>("screenshot-area");
        commandShiftKey(&scene.view, Qt::Key_Dollar, 5);
        QTRY_VERIFY(area->isVisible());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier, 1);
        QTRY_VERIFY(!area->isVisible());
        // Command-Shift-P shows the same crosshair (Lily Hewitt, 2026-11-04), and the application
        // gets neither the letter nor the chord.
        commandShiftKey(&scene.view, Qt::Key_P, 25);
        QTRY_VERIFY(area->isVisible());
        QCOMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier, 1);
        QTRY_VERIFY(!area->isVisible());
        // The keyboard goes back to the application, not the desktop.
        QTRY_VERIFY(client->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view, "ok"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString("ok"));
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
    }
    void aboutComputerOpensFromTheAppleMenuAndReturnsKeyboardToItsApplication()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath()+"/native-probe",{"About"});
        const auto stop=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        QTRY_VERIFY(!first(manager,"Native Probe About").isEmpty());
        QDBusInterface probe("org.frankenstein.NativeProbeAbout","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        const auto application=manager.activeApplication();
        auto *apple=visualItem(scene.view.contentItem(),"bar-entry-0");
        QVERIFY(apple);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},apple->mapToScene(QPointF(apple->width()/2,13)).toPoint());
        auto *command=visualItem(scene.view.contentItem(),"desktop-command-about");
        QTRY_VERIFY(command && command->isVisible());
        command->parentItem()->ensurePolished();
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},command->mapToScene(QPointF(command->width()/2,command->height()/2)).toPoint());
        auto *window=visualItem(scene.view.contentItem(),"about-computer-window");
        QVERIFY(window);QTRY_VERIFY(window->isVisible() && window->hasActiveFocus());
        QVERIFY(!manager.shellModal());
        const auto snapshot=manager.computerInformation();
        bool measured=false;
        for(const auto &value:snapshot.value("applications").toList()){
            const auto row=value.toMap();
            if(row.value("name").toString()==application)
                measured=row.value("known").toBool() && row.value("rssBytes").toLongLong()>0;
        }
        QVERIFY2(measured,"The live native application's resident memory was not measured");
        QVERIFY(capture(scene.view,"about-computer-native.png"));
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"),QString("driver-ready"));
        QTest::qWait(500);
        QVERIFY(keyboard.send("chord super+w","ok"));
        QTRY_VERIFY(!window->isVisible());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        QVERIFY(keyboard.send("type back to app","ok"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(),QString("back to app"));
        keyboard.process.write("quit\n");QVERIFY(keyboard.process.waitForFinished(3000));
        probe.asyncCall("Finish");QTRY_COMPARE(app.state(),QProcess::NotRunning);
    }
    void calculatorTakesRealKeyboardAndCopiesAResultToItsApplication()
    {
        NativeScene scene;QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess app;app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath()+"/native-probe",{"Calculator"});
        const auto stop=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        QTRY_VERIFY(!first(manager,"Native Probe Calculator").isEmpty());
        QDBusInterface probe("org.frankenstein.NativeProbeCalculator","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        auto *apple=visualItem(scene.view.contentItem(),"bar-entry-0");QVERIFY(apple);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},apple->mapToScene(QPointF(apple->width()/2,13)).toPoint());
        auto *command=visualItem(scene.view.contentItem(),"desktop-command-calculator");
        QTRY_VERIFY(command && command->isVisible());
        command->parentItem()->ensurePolished();
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},command->mapToScene(QPointF(command->width()/2,command->height()/2)).toPoint());
        auto *calculator=visualItem(scene.view.contentItem(),"calculator-window");QVERIFY(calculator);
        QTRY_VERIFY(calculator->isVisible() && calculator->hasActiveFocus());
        QVERIFY(!manager.shellModal());
        LineProcess keyboard;keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"),QString("driver-ready"));QTest::qWait(500);
        QVERIFY(keyboard.send("type 12","ok"));
        QVERIFY(keyboard.send("chord shift+8","ok")); // US-layout multiply key through the host.
        QVERIFY(keyboard.send("type 3","ok"));QVERIFY(keyboard.send("key return","ok"));
        QTRY_COMPARE(calculator->property("display").toString(),QString("36"));
        QVERIFY(capture(scene.view,"calculator-native.png"));
        QVERIFY(keyboard.send("chord super+c","ok"));
        auto *clipboard=qobject_cast<Clipboard *>(manager.clipboard());QVERIFY(clipboard);
        QTRY_COMPARE(clipboard->text(),QString("36"));
        QVERIFY(keyboard.send("chord super+w","ok"));QTRY_VERIFY(!calculator->isVisible());
        // The application has the keyboard again: its surface, not just its text input from before
        // the calculator opened (a paste sent earlier went nowhere, Sammy 2026-11-04).
        const auto id=first(manager,"Native Probe Calculator").value("id").toULongLong();
        auto *client=visualItem(scene.view.contentItem(),"client-"+QString::number(id));QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        QVERIFY(keyboard.send("chord super+v","ok"));
        // Asked without blocking: this process is the compositor, and the probe's paste reads the
        // desktop's copy from it. A blocking call froze that transfer until the probe gave up after
        // a second and pasted nothing (Sammy 2026-11-04, from the probe's Wayland log).
        const auto probeText=[&]{
            QDBusPendingCall call=probe.asyncCall("Text");
            QDBusPendingCallWatcher watcher(call);
            (void)QTest::qWaitFor([&]{return watcher.isFinished();},5000);
            return QDBusReply<QString>(call).value();
        };
        QTRY_COMPARE(probeText(),QString("36"));
        keyboard.process.write("quit\n");QVERIFY(keyboard.process.waitForFinished(3000));
        probe.asyncCall("Finish");QTRY_COMPARE(app.state(),QProcess::NotRunning);
    }
    void realKeyboardDesktopShortcuts_data()
    {
        QTest::addColumn<QByteArray>("chord");
        QTest::addColumn<QString>("action");
        for (const auto &modifier : {QByteArray("super"), QByteArray("ctrl")})
            for (const auto &pair : {std::pair{"i", "info"}, {"o", "open"}, {"c", "copy"},
                                     {"a", "select-all"}, {"n", "new-folder"},
                                     {"d", "duplicate"}, {"backspace", "trash"}, {"e", "eject-guard"}})
                QTest::newRow((modifier+"+"+pair.first).constData()) << modifier+"+"+pair.first << QString(pair.second);
        QTest::newRow("F2") << QByteArray("f2") << QString("rename");
        QTest::newRow("Escape-drag") << QByteArray("escape") << QString("cancel-drag");
        QTest::newRow("Escape-selection") << QByteArray("escape") << QString("cancel-selection");
    }
    void realKeyboardDesktopShortcuts()
    {
        QFETCH(QByteArray, chord);
        QFETCH(QString, action);
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QTRY_VERIFY(scene.view.isActive() && manager.desktopActive());
        auto *items = qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(items && QDir().mkpath(items->directory()+"/Keyboard fixture"));
        items->refresh();
        QString key;
        for (int row=0; row<items->rowCount(); ++row)
            if (items->data(items->index(row), DesktopItems::NameRole)=="Keyboard fixture")
                key=items->data(items->index(row), DesktopItems::KeyRole).toString();
        QVERIFY(!key.isEmpty());
        items->select(key);
        QCOMPARE(items->selectionCount(), 1);
        const auto count=items->rowCount();
        if (action=="cancel-drag") { items->beginDrag(); QVERIFY(items->dragging()); }
        if (action=="cancel-selection") { QVERIFY(items->beginSelection(300,300)); QVERIFY(items->selecting()); }
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500); // The owned Sway must apply the new virtual device's US keymap.
        if (action=="copy") { QGuiApplication::clipboard()->clear(); QTRY_VERIFY(QGuiApplication::clipboard()->text().isEmpty()); }
        QVERIFY2(keyboard.send("chord "+QString::fromLatin1(chord), "ok"), qPrintable(keyboard.lines.join(" | ")));
        if (action=="info") QTRY_VERIFY(visualItem(scene.view.contentItem(), "info-"+key));
        else if (action=="open") QTRY_COMPARE(manager.rowCount(), 1);
        else if (action=="copy") QTRY_COMPARE(QGuiApplication::clipboard()->text(), QString("Keyboard fixture"));
        else if (action=="select-all") QTRY_COMPARE(items->selectionCount(), count);
        else if (action=="new-folder" || action=="rename") {
            auto *dialog=scene.view.rootObject()->findChild<QObject *>("desktop-name-dialog");
            QVERIFY(dialog);
            QTRY_VERIFY(dialog->property("opened").toBool());
            QCOMPARE(dialog->property("operation").toString(), action=="rename" ? QString("rename") : QString("create"));
            auto *field=visualItem(scene.view.contentItem(),"desktop-name-field");
            QVERIFY(field);
            QTRY_VERIFY(field->hasActiveFocus());
            QVERIFY(keyboard.send("chord super+a", "ok"));
            QVERIFY(keyboard.send("type keyboard field", "ok"));
            QTRY_COMPARE(field->property("text").toString(),QString("keyboard field"));
            QVERIFY(keyboard.send("chord super+a", "ok"));
            QVERIFY(keyboard.send("chord super+c", "ok"));
            QTRY_COMPARE(QGuiApplication::clipboard()->text(),QString("keyboard field"));
            QVERIFY(keyboard.send("type replaced", "ok"));
            QTRY_COMPARE(field->property("text").toString(),QString("replaced"));
            QVERIFY(keyboard.send("chord super+a", "ok"));
            QVERIFY(keyboard.send("chord super+v", "ok"));
            QTRY_COMPARE(field->property("text").toString(),QString("keyboard field"));
            QVERIFY(keyboard.send("chord super+.", "ok"));
            QTRY_VERIFY(!dialog->property("visible").toBool());
            QCOMPARE(items->rowCount(), count); // Command-period cancelled without writing.
        }
        else if (action=="duplicate") QTRY_COMPARE(items->rowCount(), count+1);
        else if (action=="trash") QTRY_VERIFY(!QFileInfo::exists(items->directory()+"/Keyboard fixture"));
        else if (action=="cancel-drag") QTRY_VERIFY(!items->dragging());
        else if (action=="cancel-selection") QTRY_VERIFY(!items->selecting());
        else if (action=="eject-guard") {
            // No physical drives are present in this fixture. This tests only
            // the disabled shortcut; an actual mounted-drive case is separate.
            QVERIFY(items->selectedDrive().isEmpty());
            QTest::qWait(150);
            QVERIFY(QFileInfo::exists(items->directory()+"/Keyboard fixture"));
            QCOMPARE(items->selectionCount(), 1);
        }
        QVERIFY(capture(scene.view,"real-keyboard-desktop-"+QString::fromLatin1(chord).replace('+','-')+".png"));
        keyboard.process.write("quit\n");
        QVERIFY(keyboard.process.waitForFinished(3000));
    }
    void realKeyboardUnboundCommandLettersNeverTypeIntoShellFields_data()
    {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("fieldName");
        QTest::addColumn<QByteArray>("letter");
        for (auto field : {std::pair{"applications", "application-search"},
                           {"keyboard", "keyboard-try"}, {"new-folder", "desktop-name-field"},
                           {"screenshot", "screenshot-path"}, {"desktop-picture", "picture-folder"},
                           {"desktop-picture", "picture-path"}})
            for (const auto *letter : {"n", "b", "g"})
                QTest::newRow((QByteArray(field.second)+"-Command-"+letter).constData())
                    << QString(field.first) << QString(field.second) << QByteArray(letter);
    }
    void realKeyboardUnboundCommandLettersNeverTypeIntoShellFields()
    {
        // Sammy's Sticky Notes audit found that Qt text controls insert a Meta chord's
        // letter unless the shell handles it before the editor. Audit the other fields
        // through the same real US-keymap path; report failures without changing src/.
        QFETCH(QString, action);
        QFETCH(QString, fieldName);
        QFETCH(QByteArray, letter);
        NativeScene scene;
        QVERIFY(scene.show());
        QTRY_VERIFY(scene.view.isActive() && scene.manager->desktopActive());
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(),"dispatchShellCommand",
            Q_ARG(QVariant,QVariant(action)),Q_ARG(QVariant,QVariant(0))));
        auto *field=visualItem(scene.view.contentItem(),fieldName);
        QVERIFY(field);
        QTRY_VERIFY(field->isVisible());
        // Selecting a field is fixture setup; all text and audited chords enter via
        // the owned host keyboard, not a property setter or a synthetic QTest key.
        field->forceActiveFocus();
        QTRY_VERIFY(field->hasActiveFocus());
        QVERIFY(keyboard.send("chord ctrl+a","ok"));
        QVERIFY(keyboard.send("type unchanged fixture","ok"));
        QTRY_COMPARE(field->property("text").toString(),QString("unchanged fixture"));
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed())
            capture(scene.view,"unbound-command-"+fieldName+"-"+QString::fromLatin1(letter)+".png");});
        QVERIFY(keyboard.send("chord super+"+QString::fromLatin1(letter),"ok"));
        QTest::qWait(100); // Let both key delivery and queued editor work finish.
        QCOMPARE(field->property("text").toString(),QString("unchanged fixture"));
        QVERIFY(field->hasActiveFocus());
        QVERIFY(keyboard.send("type n","ok"));
        QTRY_COMPARE(field->property("text").toString(),QString("unchanged fixturen"));
        keyboard.process.write("quit\n");
        QVERIFY(keyboard.process.waitForFinished(3000));
    }
    void realKeyboardHardwareShortcuts()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        const auto helper=scene.files.path()+"/keyboard-controls.py";
        QFile script(helper);
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("import json,sys\nfrom pathlib import Path\n"
                     "p=Path(__file__).with_suffix('.state')\n"
                     "s=json.loads(p.read_text()) if p.exists() else {'volume':{'available':True,'value':70,'muted':False},'brightness':{'available':True,'value':40}}\n"
                     "if sys.argv[1]=='set':\n"
                     " c,v=sys.argv[2],int(sys.argv[3])\n"
                     " if c=='mute': s['volume']['muted']=bool(v)\n"
                     " else: s[c]['value']=v\n"
                     " p.write_text(json.dumps(s))\n"
                     "print(json.dumps({'error':'','state':s}))\n");
        script.close();
        SystemControls controls(helper);
        auto *panel=scene.view.rootObject()->findChild<QObject *>("quick-controls");
        QVERIFY(panel && panel->setProperty("service", QVariant::fromValue(static_cast<QObject *>(&controls))));
        // Destroy the QML binding before the stack-owned service disappears.
        const auto unbind=qScopeGuard([&]{panel->setProperty("service", QVariant::fromValue(scene.manager->systemControls()));});
        QTRY_VERIFY(scene.view.isActive());
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        const auto level=[&](const char *name){return controls.state().value(name).toMap().value("value").toInt();};
        QVERIFY(keyboard.send("key volume-up", "ok"));
        QTRY_COMPARE(level("volume"),75); QTRY_VERIFY(!controls.busy());
        QVERIFY(keyboard.send("key volume-down", "ok"));
        QTRY_COMPARE(level("volume"),70); QTRY_VERIFY(!controls.busy());
        QVERIFY(keyboard.send("key volume-mute", "ok"));
        QTRY_VERIFY(controls.state().value("volume").toMap().value("muted").toBool());
        QTRY_VERIFY(!controls.busy());
        QVERIFY(keyboard.send("key brightness-up", "ok"));
        QTRY_COMPARE(level("brightness"),45); QTRY_VERIFY(!controls.busy());
        QVERIFY(keyboard.send("key brightness-down", "ok"));
        QTRY_COMPARE(level("brightness"),40); QTRY_VERIFY(!controls.busy());
        keyboard.process.write("quit\n");
        QVERIFY(keyboard.process.waitForFinished(3000));
    }
    void realKeyboardApplicationAndShellChords()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager=*scene.manager;
        QProcess a,b;
        const auto stop=qScopeGuard([&]{for(auto *p:{&a,&b}) if(p->state()!=QProcess::NotRunning){p->kill();p->waitForFinished(3000);}});
        for (auto pair:{std::pair{&a,"KeyboardA"},std::pair{&b,"KeyboardB"}}) {
            pair.first->setProcessEnvironment(scene.childEnvironment());
            pair.first->start(QCoreApplication::applicationDirPath()+"/native-probe", {pair.second});
            QVERIFY(pair.first->waitForStarted());
            QTRY_VERIFY(!first(manager,"Native Probe "+QString(pair.second)).isEmpty());
        }
        QDBusInterface api("org.frankenstein.NativeProbeKeyboardA","/Probe","org.frankenstein.NativeProbe");
        QVERIFY(api.isValid());
        const auto id=first(manager,"Native Probe KeyboardA").value("id").toULongLong();
        manager.activate(id);
        QTRY_VERIFY(first(manager,"Native Probe KeyboardA").value("active").toBool());
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath()+"/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        QVERIFY(keyboard.send("chord super+tab", "ok"));
        QTRY_VERIFY(first(manager,"Native Probe KeyboardB").value("active").toBool());
        QVERIFY(keyboard.send("chord super+shift+tab", "ok"));
        QTRY_VERIFY(first(manager,"Native Probe KeyboardA").value("active").toBool());
        QVERIFY(keyboard.send("chord super+h", "ok"));
        QTRY_VERIFY(!first(manager,"Native Probe KeyboardA").value("visible").toBool());
        manager.activate(id,true);
        QTRY_VERIFY(probeAcceptsTextInput(api));
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(),"dispatchShellCommand",
            Q_ARG(QVariant,QVariant("keyboard")),Q_ARG(QVariant,QVariant(0))));
        auto *panels=visualItem(scene.view.contentItem(),"control-panels-window");
        QVERIFY(panels);
        QTRY_VERIFY(panels->isVisible() && panels->hasActiveFocus());
        QVERIFY(keyboard.send("chord super+w", "ok"));
        QTRY_VERIFY(!panels->isVisible());
        QTRY_VERIFY(probeAcceptsTextInput(api));
        QVERIFY(keyboard.send("chord alt+d", "ok"));
        auto *search=visualItem(scene.view.contentItem(),"application-search");
        QVERIFY(search);
        QTRY_VERIFY(search->hasActiveFocus());
        QVERIFY(keyboard.send("type keyboard fixture", "ok"));
        QTRY_COMPARE(search->property("text").toString(), QString("keyboard fixture"));
        QVERIFY(keyboard.send("chord super+a", "ok"));
        QTRY_COMPARE(search->property("selectedText").toString(), QString("keyboard fixture"));
        QVERIFY(keyboard.send("chord super+c", "ok"));
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QString("keyboard fixture"));
        QVERIFY(keyboard.send("type replaced", "ok"));
        QTRY_COMPARE(search->property("text").toString(), QString("replaced"));
        QVERIFY(keyboard.send("chord super+a", "ok"));
        QVERIFY(keyboard.send("chord super+v", "ok"));
        QTRY_COMPARE(search->property("text").toString(), QString("keyboard fixture"));
        QVERIFY(keyboard.send("key escape", "ok"));
        QTRY_VERIFY(probeAcceptsTextInput(api));
        QVERIFY(keyboard.send("chord super+q", "ok"));
        QTRY_COMPARE(a.state(), QProcess::NotRunning);
        // The most recently used application comes forward: the Finder, because Control Panels
        // (the desktop's own window) was used after KeyboardB (Sammy, reviewing Rocky's audit).
        QTRY_VERIFY(manager.desktopActive());
        QVERIFY(!first(manager,"Native Probe KeyboardB").value("active").toBool());
        manager.activate(first(manager,"Native Probe KeyboardB").value("id").toULongLong());
        QTRY_VERIFY(first(manager,"Native Probe KeyboardB").value("active").toBool());
        QDBusInterface apiB("org.frankenstein.NativeProbeKeyboardB","/Probe","org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(apiB));
        QVERIFY(keyboard.send("chord alt+q", "ok"));
        QTRY_COMPARE(b.state(), QProcess::NotRunning);
        keyboard.process.write("quit\n");
        QVERIFY(keyboard.process.waitForFinished(3000));
    }
    void shiftedCommandChordsFromARealKeyboardReachTheDesktop_data()
    {
        QTest::addColumn<bool>("applicationFocused");
        QTest::newRow("desktop") << false;
        QTest::newRow("application") << true;
    }
    void shiftedCommandChordsFromARealKeyboardReachTheDesktop()
    {
        // Lily Hewitt, 2026-11-02: Command-Shift-3/4 did nothing on her keyboard. Real key events carry
        // the layout, so Qt offers every spelling (Command-Shift-3 and Command-#); two of a
        // Shortcut's sequences matched and Qt reported it as ambiguous instead of activating it.
        // QTest's keys have no layout and matched once, so this types through the owned host Sway's
        // virtual keyboard, as hardware does.
        QFETCH(bool, applicationFocused);
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QTRY_VERIFY(scene.view.isActive() && manager.desktopActive());
        QProcess keyboard;
        keyboard.setProcessEnvironment(QProcessEnvironment::systemEnvironment()); // The host Sway.
        keyboard.start(QCoreApplication::applicationDirPath() + "/virtual-keyboard-driver");
        const auto stop = qScopeGuard([&] {
            if (keyboard.state() != QProcess::NotRunning) { keyboard.kill(); keyboard.waitForFinished(3000); }
        });
        QVERIFY(keyboard.waitForStarted());
        QVERIFY(keyboard.waitForReadyRead(5000));
        QCOMPARE(keyboard.readLine().trimmed(), QByteArray("driver-ready"));
        const auto send = [&](const QByteArray &command) {
            keyboard.write(command + "\n");
            return keyboard.waitForReadyRead(5000) && keyboard.readLine().trimmed() == "ok";
        };
        // A new virtual keyboard's first keys can arrive before Sway has applied its keymap.
        QTest::qWait(500);
        QVERIFY(send("type a"));
        QTest::qWait(500);
        QProcess app;
        const auto stopApp=qScopeGuard([&]{if(app.state()!=QProcess::NotRunning){app.kill();app.waitForFinished(3000);}});
        if (applicationFocused) {
            app.setProcessEnvironment(scene.childEnvironment());
            app.start(QCoreApplication::applicationDirPath()+"/native-probe", {"RealShots"});
            QTRY_VERIFY(!first(manager,"Native Probe RealShots").isEmpty());
            QDBusInterface probe("org.frankenstein.NativeProbeRealShots","/Probe","org.frankenstein.NativeProbe");
            QTRY_VERIFY(probeAcceptsTextInput(probe));
        }
        const auto pictureOnClipboard = [] {
            const auto *data = QGuiApplication::clipboard()->mimeData();
            return data && data->hasFormat("image/png") ? QImage::fromData(data->data("image/png"), "PNG") : QImage();
        };
        QGuiApplication::clipboard()->clear();
        QTRY_VERIFY(pictureOnClipboard().isNull());
        QVERIFY(send("chord super+shift+3"));
        QTRY_VERIFY_WITH_TIMEOUT(!pictureOnClipboard().isNull(), 3000);
        QCOMPARE(pictureOnClipboard().size(), scene.view.size()*scene.view.devicePixelRatio());
        auto *area = scene.view.rootObject()->findChild<QQuickItem *>("screenshot-area");
        QVERIFY(area && !area->isVisible());
        QVERIFY(send("chord super+shift+4"));
        QTRY_VERIFY(area->isVisible());
        QVERIFY(send("key escape"));
        QTRY_VERIFY(!area->isVisible());
        auto *tool=scene.view.rootObject()->findChild<QObject *>("screenshot-dialog");
        QVERIFY(tool);
        for (const auto *chord : {"chord super+shift+s", "chord alt+shift+s"}) {
            QVERIFY(send(chord));
            QTRY_VERIFY(tool->property("opened").toBool());
            QVERIFY(send("key escape"));
            QTRY_VERIFY(!tool->property("visible").toBool());
        }
        // Command-? (Command-Shift-/) opens the Help Center the same way.
        QVERIFY(send("chord super+shift+/"));
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "help-window") &&
                    visualItem(scene.view.contentItem(), "help-window")->isVisible());
        keyboard.write("quit\n");
        QVERIFY(keyboard.waitForFinished(5000));
    }
    void stickyNotesTakeTheRealKeyboardFromAnApplication()
    {
        // A note made while an application is in front gets the typing, through the owned host
        // Sway's virtual keyboard as hardware does; Command-N and Command-W work in it.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *notes = qobject_cast<StickyNotes *>(manager.stickies());
        QVERIFY(notes);
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Notes"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Notes").isEmpty());
        QDBusInterface probe("org.frankenstein.NativeProbeNotes", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment()); // The host Sway.
        keyboard.process.start(QCoreApplication::applicationDirPath() + "/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        QVERIFY(QMetaObject::invokeMethod(scene.view.rootObject(), "dispatchShellCommand",
                                          Q_ARG(QVariant, QVariant(QString("sticky-new"))), Q_ARG(QVariant, QVariant(0))));
        QTRY_COMPARE(notes->count(), 1);
        const auto firstNote = notes->data(notes->index(0), StickyNotes::IdRole).toInt();
        QQuickItem *text = nullptr;
        QTRY_VERIFY((text = visualItem(scene.view.contentItem(), "sticky-text-" + QString::number(firstNote))) &&
                    text->hasActiveFocus());
        QTRY_VERIFY(manager.desktopActive());
        QVERIFY(keyboard.send("type note one", "ok"));
        QTRY_COMPARE(notes->text(firstNote), QString("note one"));
        QCOMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString());
        QVERIFY(capture(scene.view, "native-sticky-note.png"));
        // Command-N: another note, with the keyboard; Command-W on it (empty) closes it at once.
        QVERIFY(keyboard.send("chord super+n", "ok"));
        QTRY_COMPARE(notes->count(), 2);
        QVERIFY(keyboard.send("chord super+w", "ok"));
        QTRY_COMPARE(notes->count(), 1);
        QCOMPARE(notes->text(firstNote), QString("note one"));
        // Back to the application: its typing goes to it again.
        manager.activate(first(manager, "Native Probe Notes").value("id").toULongLong());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        QVERIFY(keyboard.send("type app", "ok"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString("app"));
        QCOMPARE(notes->text(firstNote), QString("note one"));
        keyboard.process.write("quit\n");
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
    }
    void screenshotsGoStraightToTheClipboard()
    {
        // Command-Shift-3: the whole desktop; Command-Shift-4: drag across an area. Both put a PNG
        // picture on the clipboard, with no dialog; Escape leaves the clipboard as it was.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard && clipboard->active());
        // Read when checking: the window settles at its output's scale after it shows.
        const auto dpr = [&] { return scene.view.devicePixelRatio(); };
        const auto pictureOnClipboard = [] {
            const auto *data = QGuiApplication::clipboard()->mimeData();
            return data && data->hasFormat("image/png") ? QImage::fromData(data->data("image/png"), "PNG") : QImage();
        };
        // Keys reach the desktop's shortcuts once its window is active (the first chord was lost before).
        QTRY_VERIFY(scene.view.isActive() && manager.desktopActive());
        commandShiftKey(&scene.view, Qt::Key_NumberSign, 4);
        QTRY_COMPARE(pictureOnClipboard().size(), scene.view.size() * dpr());
        QTRY_COMPARE(clipboard->kind(), QString("picture"));
        QVERIFY(clipboard->selectionMimeTypes().contains("image/png"));
        QVERIFY(!manager.shellModal());

        auto *area = scene.view.rootObject()->findChild<QQuickItem *>("screenshot-area");
        QVERIFY(area);
        commandShiftKey(&scene.view, Qt::Key_Dollar, 5);
        QTRY_VERIFY(area->isVisible());
        QVERIFY(manager.shellModal());
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, QPoint(100, 100));
        QTest::mouseMove(&scene.view, QPoint(200, 160));
        QTest::mouseMove(&scene.view, QPoint(300, 250));
        QVERIFY(capture(scene.view, "native-screenshot-area.png")); // The drag rectangle, for review.
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, QPoint(300, 250));
        QTRY_VERIFY(!area->isVisible());
        QVERIFY(!manager.shellModal());
        QTRY_COMPARE(pictureOnClipboard().size(), QSize(qRound(200 * dpr()), qRound(150 * dpr())));

        // A drag from an odd point out past the bottom-right corner at 1.5x still copies (Rocky's
        // counterexample: rounding the size separately reached one pixel past the picture).
        commandShiftKey(&scene.view, Qt::Key_Dollar, 5);
        QTRY_VERIFY(area->isVisible());
        const auto full = scene.view.size() * dpr();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, QPoint(1, 1));
        QTest::mouseMove(&scene.view, QPoint(scene.view.width() + 40, scene.view.height() + 40));
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, QPoint(scene.view.width() + 40, scene.view.height() + 40));
        QTRY_VERIFY(!area->isVisible());
        QTRY_COMPARE(pictureOnClipboard().size(),
                     QSize(full.width() - qRound(dpr()), full.height() - qRound(dpr())));

        const auto before = QGuiApplication::clipboard()->mimeData()->data("image/png");
        // Any other button cancels, the middle one too.
        commandShiftKey(&scene.view, Qt::Key_Dollar, 5);
        QTRY_VERIFY(area->isVisible());
        QTest::mouseClick(&scene.view, Qt::MiddleButton, {}, QPoint(400, 300));
        QTRY_VERIFY(!area->isVisible());
        QVERIFY(!manager.shellModal());
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->data("image/png"), before);
        commandShiftKey(&scene.view, Qt::Key_Dollar, 5);
        QTRY_VERIFY(area->isVisible());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier, 1);
        QTRY_VERIFY(!area->isVisible());
        QVERIFY(!manager.shellModal());
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->data("image/png"), before);
    }
    void puzzleAndScreenshotToolWorkThroughTheDesktop()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        const auto click = [&](const QString &name) {
            if (scene.view.grabWindow().isNull()) return false;
            auto *item = visualItem(scene.view.contentItem(), name);
            if (!item || !item->isVisible() || !item->isEnabled()) return false;
            QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                             item->mapToScene(QPointF(item->width()/2,item->height()/2)).toPoint());
            return true;
        };
        QVERIFY(click("bar-entry-0"));
        QVERIFY(click("desktop-command-puzzle"));
        QTRY_VERIFY(!first(manager,"Puzzle").isEmpty());
        const auto id = first(manager,"Puzzle").value("id").toULongLong();
        const auto window = [&]() -> QVariantMap {
            for (const auto &entry : manager.snapshot().value("windows").toList())
                if (entry.toMap().value("id").toULongLong()==id) return entry.toMap();
            return {};
        };
        QVERIFY(window().value("serverDecorated").toBool());
        QVERIFY(!window().value("canZoom").toBool());
        auto *client = visualItem(scene.view.contentItem(),"client-"+QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Left,{},105);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Left,{},105);
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Right,{},106);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Right,{},106);
        QTRY_VERIFY(window().value("title").toString().contains("move"));
        QVERIFY(capture(scene.view,"native-puzzle.png"));
        screenshotKey(&scene.view);
        auto *panel=scene.view.rootObject()->findChild<QObject *>("screenshot-dialog");
        auto *tool=qobject_cast<ScreenshotService *>(manager.screenshots());
        QVERIFY(panel && tool);
        QTRY_VERIFY(panel->property("opened").toBool());
        QVERIFY(manager.shellModal());
        QCOMPARE(tool->imageSize(),scene.view.size()*scene.view.devicePixelRatio());
        auto *preview=visualItem(scene.view.contentItem(),"screenshot-preview");
        auto *selection=visualItem(scene.view.contentItem(),"screenshot-selection");
        QVERIFY(preview && selection);
        QTRY_COMPARE(preview->property("status").toInt(),1);
        QVERIFY(!scene.view.grabWindow().isNull());
        const auto paintedWidth=preview->property("paintedWidth").toReal();
        const auto paintedHeight=preview->property("paintedHeight").toReal();
        const auto left=(selection->width()-paintedWidth)/2;
        const auto top=(selection->height()-paintedHeight)/2;
        const auto start=selection->mapToScene(QPointF(left+paintedWidth*0.25,top+paintedHeight*0.25)).toPoint();
        const auto end=selection->mapToScene(QPointF(left+paintedWidth*0.75,top+paintedHeight*0.75)).toPoint();
        QTest::mousePress(&scene.view,Qt::LeftButton,{},start);
        QTest::mouseMove(&scene.view,end,30);
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},end);
        QVERIFY(tool->selection().width()>0 && tool->selection().width()<tool->imageSize().width());
        const auto croppedSize=tool->selection().size();
        const auto path=scene.files.path()+"/Screenshot.png";
        auto *field=visualItem(scene.view.contentItem(),"screenshot-path");
        QVERIFY(field);
        field->setProperty("text",path);
        QVERIFY(capture(scene.view,"native-screenshot-tool.png"));
        QVERIFY(click("screenshot-save"));
        QTRY_VERIFY(!manager.shellModal());
        QCOMPARE(QImage(path).size(),croppedSize);
        QVERIFY(tool->preview().isEmpty());
        screenshotKey(&scene.view);
        QTRY_VERIFY(panel->property("opened").toBool());
        QVERIFY(click("screenshot-cancel"));
        QTRY_VERIFY(!manager.shellModal());
        QVERIFY(tool->preview().isEmpty());
        QTRY_VERIFY(client->hasActiveFocus());
        altKey(&scene.view,Qt::Key_Q,16);
        QTRY_COMPARE(manager.rowCount(),0);
    }
    void bluetoothOpensFromApplicationsAndReturnsKeyboardToTheActiveApp()
    {
        // No host BlueZ in this venue: this verifies desktop routing and input,
        // while bluetooth-tests/session qualification use the private fake bus.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Bluetooth"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Bluetooth").isEmpty());
        const auto id = first(manager, "Native Probe Bluetooth").value("id").toULongLong();
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        auto *browser = scene.view.rootObject()->findChild<QObject *>("application-browser");
        auto *panel = scene.view.rootObject()->findChild<QObject *>("bluetooth-panel");
        auto *catalog = qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(browser && panel && catalog);
        const auto service = panel->property("service").value<QObject *>();
        QSignalSpy errors(&manager, &NativeManager::errorOccurred);
        altKey(&scene.view, Qt::Key_D, 32);
        QTRY_VERIFY(browser->property("opened").toBool());
        QTRY_VERIFY(catalog->ready());
        auto *search = visualItem(scene.view.contentItem(), "application-search");
        QVERIFY(search);
        QTRY_VERIFY(search->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view, "bluetooth"));
        QTRY_COMPARE(catalog->count(), 1);
        QCOMPARE(catalog->item(0).value("name").toString(), QString("Bluetooth"));
        QVERIFY(capture(scene.view, "native-bluetooth-in-applications.png"));
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Return, {}, 28);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Return, {}, 28);
        QTRY_VERIFY(panel->property("opened").toBool());
        // The modeless Control Panels window comes forward with the keyboard, as the desktop's.
        auto *window = visualItem(scene.view.contentItem(), "control-panels-window");
        QVERIFY(window);
        QTRY_VERIFY(window->hasActiveFocus());
        QVERIFY(!manager.shellModal());
        QTRY_VERIFY(manager.desktopActive());
        QVERIFY(!browser->property("visible").toBool());
        QCOMPARE(panel->property("service").value<QObject *>(), service);
        QCOMPARE(manager.rowCount(), 1);
        QVERIFY(capture(scene.view, "native-bluetooth-from-applications.png"));
        // Closing it goes back to the application it was opened from.
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTRY_VERIFY(!panel->property("opened").toBool());
        QTRY_VERIFY(client->hasActiveFocus());
        QDBusInterface probe("org.frankenstein.NativeProbeBluetooth", "/Probe",
                             "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        // The item has focus before the probe's window is active again; keys typed sooner are lost.
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(probe), 3000);
        QVERIFY(typeAscii(&scene.view, "bluetooth works"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString("bluetooth works"));
        QCOMPARE(errors.count(), 0);
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
        QCOMPARE(app.exitStatus(), QProcess::NormalExit);
        QCOMPARE(app.exitCode(), 0);
    }
    void controlAndCommandCopyAndPasteFromARealKeyboard()
    {
        // Lily Hewitt, 2026-11-05: Control-C and Control-V stopped working (right-click Copy and
        // Paste still did). Through the host keyboard, as she types: Control chords as Linux
        // applications know them, then the Command (Super) chords the desktop translates.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard);
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Chords"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Chords").isEmpty());
        QDBusInterface probe("org.frankenstein.NativeProbeChords", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath() + "/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        const auto text = [&] { return QDBusReply<QString>(probe.call("Text")).value(); };
        for (const QString modifier : {"ctrl", "super"}) {
            qInfo() << "Chords with" << modifier;
            QVERIFY(keyboard.send("type copy " + modifier, "ok"));
            QTRY_COMPARE(text(), "copy " + modifier);
            QVERIFY(keyboard.send("chord " + modifier + "+a", "ok"));
            QVERIFY(keyboard.send("chord " + modifier + "+c", "ok"));
            QTRY_COMPARE(clipboard->text(), "copy " + modifier);
            QVERIFY(keyboard.send("chord " + modifier + "+a", "ok"));
            QVERIFY(keyboard.send("type x", "ok"));
            QTRY_COMPARE(text(), QString("x"));
            QVERIFY(keyboard.send("chord " + modifier + "+v", "ok"));
            QTRY_COMPARE(text(), "xcopy " + modifier);
            QVERIFY(keyboard.send("chord " + modifier + "+a", "ok"));
            QVERIFY(keyboard.send("chord " + modifier + "+x", "ok"));
            QTRY_COMPARE(text(), QString());
        }
        keyboard.process.write("quit\n");
        QVERIFY(keyboard.process.waitForFinished(3000));
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
    }
    void firefoxControlAndCommandCopyAndPasteFromARealKeyboard()
    {
        // The same chords in Firefox, which Lily Hewitt types in most: a text area whose value
        // the page title shows.
        if (!QFileInfo::exists("/usr/lib/firefox/firefox"))
            QSKIP("This browser workflow needs the installed Firefox.");
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *clipboard = qobject_cast<Clipboard *>(manager.clipboard());
        QVERIFY(clipboard);
        const auto profile=scene.files.path()+"/chords-profile";
        const auto home=scene.files.path()+"/home";
        QVERIFY(QDir().mkpath(home));
        QVERIFY(QDir().mkpath(profile+"/browsers/firefox"));
        QFile preferences(profile+"/browsers/firefox/prefs.js");
        QVERIFY(preferences.open(QIODevice::WriteOnly));
        preferences.write("user_pref(\"browser.aboutwelcome.enabled\",false);\n"
                          "user_pref(\"browser.shell.checkDefaultBrowser\",false);\n"
                          "user_pref(\"browser.startup.homepage_override.mstone\",\"ignore\");\n"
                          "user_pref(\"extensions.enabledScopes\",1);\n"
                          "user_pref(\"extensions.autoDisableScopes\",15);\n"
                          "user_pref(\"datareporting.policy.firstRunURL\",\"\");\n");
        preferences.close();
        QFile page(home+"/chords.html");
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("<!doctype html><title>Chords loading</title>"
                   "<textarea id=t style='position:fixed;inset:0'></textarea>"
                   "<script>t.addEventListener('input',()=>document.title='Chords ['+t.value+']');"
                   "addEventListener('load',()=>requestAnimationFrame(()=>{t.focus();document.title='Chords []';}));</script>");
        page.close();
        frankenstein::applications::LaunchPlan plan;
        plan.program="/usr/lib/firefox/firefox";
        plan.arguments={"--new-window",QUrl::fromLocalFile(page.fileName()).toString()};
        QString error;
        QVERIFY2(prepareApplicationAppearance(profile,error),qPrintable(error));
        QVERIFY2(prepareStyledApplication(plan,profile,error),qPrintable(error));
        auto environment=nativeApplicationEnvironment(QProcessEnvironment::systemEnvironment(),
                          QString::fromUtf8(scene.compositor.socketName()),profile,externalApplicationPlugins());
        environment.insert("HOME",home);
        environment.insert("MOZ_GTK_TITLEBAR_DECORATION","client");
        silenceFixtureAudio(environment,scene.files.path());
        QProcess browser;
        browser.setProcessEnvironment(environment);
        browser.setStandardErrorFile(qEnvironmentVariable("FRANKENSTEIN_EVIDENCE_DIR")+"/firefox-chords.txt");
        const auto stop=qScopeGuard([&]{if(browser.state()!=QProcess::NotRunning){browser.kill();browser.waitForFinished(5000);}});
        const auto failure=qScopeGuard([&]{if(QTest::currentTestFailed())capture(scene.view,"firefox-chords-failed.png");});
        browser.start(plan.program,plan.arguments);
        QVERIFY(browser.waitForStarted());
        const auto title=[&] {
            for(const auto &entry:manager.snapshot().value("windows").toList())
                if(entry.toMap().value("title").toString().startsWith("Chords ["))
                    return entry.toMap().value("title").toString().section(" — ",0,0).section(" - ",0,0);
            return QString();
        };
        QVERIFY2(QTest::qWaitFor([&]{return !title().isEmpty();},20000),
                 qPrintable(QJsonDocument::fromVariant(manager.snapshot()).toJson()));
        quint64 id=0;
        for(const auto &entry:manager.snapshot().value("windows").toList())
            if(entry.toMap().value("title").toString().startsWith("Chords ["))id=entry.toMap().value("id").toULongLong();
        auto *client=qobject_cast<QWaylandQuickShellSurfaceItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(id)));
        QVERIFY(client);
        manager.moveWindow(id,130,80);
        manager.resizeWindow(id,700,400);
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        const auto point=client->mapToScene(client->mapFromSurface(QPointF(300,200))).toPoint();
        QTest::mouseMove(&scene.view,point);QTest::qWait(60);
        QTest::mouseClick(&scene.view,Qt::LeftButton,{},point);
        QTest::qWait(300);
        LineProcess keyboard;
        keyboard.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        keyboard.process.start(QCoreApplication::applicationDirPath() + "/virtual-keyboard-driver");
        QCOMPARE(keyboard.next("driver-ready"), QString("driver-ready"));
        QTest::qWait(500);
        for (const QString modifier : {"ctrl", "super"}) {
            qInfo() << "Firefox chords with" << modifier;
            QVERIFY(keyboard.send("type copy " + modifier, "ok"));
            QTRY_COMPARE_WITH_TIMEOUT(title(), "Chords [copy " + modifier + "]", 5000);
            QVERIFY(keyboard.send("chord " + modifier + "+a", "ok"));
            QVERIFY(keyboard.send("chord " + modifier + "+c", "ok"));
            QTRY_COMPARE_WITH_TIMEOUT(clipboard->text(), "copy " + modifier, 5000);
            QVERIFY(keyboard.send("chord " + modifier + "+a", "ok"));
            QVERIFY(keyboard.send("type x", "ok"));
            QTRY_COMPARE_WITH_TIMEOUT(title(), QString("Chords [x]"), 5000);
            QVERIFY(keyboard.send("chord " + modifier + "+v", "ok"));
            QTRY_COMPARE_WITH_TIMEOUT(title(), "Chords [xcopy " + modifier + "]", 5000);
            QVERIFY(keyboard.send("chord " + modifier + "+a", "ok"));
            QVERIFY(keyboard.send("chord " + modifier + "+x", "ok"));
            QTRY_COMPARE_WITH_TIMEOUT(title(), QString("Chords []"), 5000);
        }
        keyboard.process.write("quit\n");
        QVERIFY(keyboard.process.waitForFinished(3000));
        manager.closeWindow(id);
        QTRY_VERIFY_WITH_TIMEOUT(browser.state()==QProcess::NotRunning,10000);
    }
    void applicationsTypeWithTheKeyboardLayoutInUse()
    {
        // The Keyboard panel's layout is the keymap applications are given: with German in use,
        // the keys marked Y and Z on a U.S. keyboard type z and y; back on U.S., y and z.
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *input = qobject_cast<InputSettings *>(manager.input());
        QVERIFY(input);
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Layout"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Layout").isEmpty());
        const auto id = first(manager, "Native Probe Layout").value("id").toULongLong();
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QDBusInterface probe("org.frankenstein.NativeProbeLayout", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(probe), 3000);
        QVERIFY(input->set("keyboard", "layouts", QVariantList{"de", "us"}));
        QVERIFY(input->set("keyboard", "layout", "de"));
        QVERIFY(typeAscii(&scene.view, "yz"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString("zy"));
        // Command-Option-Space, as from the keyboard, moves to the next checked layout: U.S.
        const auto both = Qt::MetaModifier | Qt::AltModifier;
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Meta, Qt::MetaModifier, 125);
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Alt, both, 56);
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Space, both, 57, " ");
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Space, both, 57, " ");
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Alt, Qt::MetaModifier, 56);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Meta, Qt::NoModifier, 125);
        QTRY_COMPARE(input->layout(), QString("us"));
        QVERIFY(typeAscii(&scene.view, "yz"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString("zyyz"));
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
        QCOMPARE(app.exitCode(), 0);
    }
    void functionKeysReachTheApplicationWithTheKeyboard()
    {
        // F10 opens the menu bar from the keyboard only while the desktop has the keyboard. Since
        // 2026-11-08 it also did over applications, so Ymir's F10 (Settings) and other programs'
        // F10 (Midnight Commander's and htop's Quit) never arrived (found 2026-11-15).
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Keys"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(manager, "Native Probe Keys").isEmpty());
        const auto id = first(manager, "Native Probe Keys").value("id").toULongLong();
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QDBusInterface probe("org.frankenstein.NativeProbeKeys", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(probeAcceptsTextInput(probe), 3000);
        const auto presses = [&] {
            return QJsonDocument::fromJson(QDBusReply<QString>(probe.call("InputState")).value().toUtf8())
                .object().value("keyPresses").toInt();
        };
        const int before = presses();
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_F10, {}, 68);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_F10, {}, 68);
        QTRY_COMPARE(presses(), before + 1);
        QTest::qWait(200);
        QVERIFY(!manager.menuOpen());
        QVERIFY(!scene.view.rootObject()->property("menuKeyboardMode").toBool());
        // With the desktop in front, F10 is the menu bar's again.
        QVERIFY(manager.activateDesktop());
        QTRY_VERIFY(manager.desktopActive());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_F10, {}, 68);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_F10, {}, 68);
        QTRY_VERIFY(manager.menuOpen());
        QCOMPARE(presses(), before + 1);
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_VERIFY(!manager.menuOpen());
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
    }
    void applicationShortcutsOpenLauncherAndRespectCloseVeto()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        QProcess a, b;
        const auto finish = qScopeGuard([&] {
            for (auto *process : {&a, &b})
                if (process->state() != QProcess::NotRunning)
                {
                    process->kill(); // Disposable qualification clients only.
                    process->waitForFinished(5000);
                }
        });
        a.setProcessEnvironment(scene.childEnvironment());
        b.setProcessEnvironment(scene.childEnvironment());
        const auto program = QCoreApplication::applicationDirPath() + "/native-probe";
        a.start(program, {"ShortcutsA"});
        QVERIFY(a.waitForStarted());
        QTRY_VERIFY(!first(manager, "Native Probe ShortcutsA").isEmpty());
        b.start(program, {"ShortcutsB"});
        QVERIFY(b.waitForStarted());
        QTRY_VERIFY(!first(manager, "Native Probe ShortcutsB").isEmpty());
        const auto id = first(manager, "Native Probe ShortcutsA").value("id").toULongLong();
        QDBusInterface apiA("org.frankenstein.NativeProbeShortcutsA", "/Probe", "org.frankenstein.NativeProbe");
        QDBusInterface apiB("org.frankenstein.NativeProbeShortcutsB", "/Probe", "org.frankenstein.NativeProbe");
        QVERIFY(apiA.isValid() && apiB.isValid());
        manager.activate(id);
        QTRY_VERIFY(first(manager, "Native Probe ShortcutsA").value("active").toBool());
        altKey(&scene.view, Qt::Key_D, 32);
        auto *browser = scene.view.rootObject()->findChild<QObject *>("application-browser");
        QVERIFY(browser);
        QTRY_VERIFY(browser->property("opened").toBool());
        QVERIFY(manager.shellModal());
        auto *search = visualItem(scene.view.contentItem(), "application-search");
        QVERIFY(search);
        QTRY_VERIFY(search->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view, "fixture"));
        QCOMPARE(search->property("text").toString(), QString("fixture"));
        altKey(&scene.view, Qt::Key_Q, 16);
        QCOMPARE(QDBusReply<int>(apiA.call("CloseRequests")).value(), 0);
        QVERIFY(manager.shellModal());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTRY_VERIFY(!manager.shellModal());
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QCOMPARE(QDBusReply<QString>(apiA.call("Text")).value(), QString());
        QVERIFY(typeAscii(&scene.view, "works"));
        QTRY_COMPARE(QDBusReply<QString>(apiA.call("Text")).value(), QString("works"));
        QVERIFY(QDBusReply<void>(apiA.call("VetoClose", true)).isValid());
        altKey(&scene.view, Qt::Key_Q, 16);
        QTRY_COMPARE(QDBusReply<int>(apiA.call("CloseRequests")).value(), 1);
        QCOMPARE(manager.rowCount(), 2);
        QCOMPARE(QDBusReply<int>(apiB.call("CloseRequests")).value(), 0);
        QVERIFY(QDBusReply<void>(apiA.call("VetoClose", false)).isValid());
        // Super is Lily Hewitt's Command key (D06); Alt+Q above remains their earlier alias.
        commandKey(&scene.view, Qt::Key_Q, 16);
        QTRY_COMPARE(a.state(), QProcess::NotRunning);
        QVERIFY(first(manager, "Native Probe ShortcutsA").isEmpty());
        QVERIFY(b.state() != QProcess::NotRunning);
        QCOMPARE(QDBusReply<int>(apiB.call("CloseRequests")).value(), 0);
        apiB.call("Finish");
        QTRY_COMPARE(b.state(), QProcess::NotRunning);
        QTRY_COMPARE(manager.rowCount(), 0);
        altKey(&scene.view, Qt::Key_Q, 16); // An empty Finder desktop is not logout.
        QVERIFY(manager.desktopActive());
        a.start(program, {"Grouped", "--two-windows"});
        QVERIFY(a.waitForStarted());
        QTRY_COMPARE(manager.rowCount(), 2);
        QCOMPARE(manager.applications().size(), 2); // Finder plus one two-window app.
        QTRY_VERIFY(first(manager, "Native Probe Grouped second").value("active").toBool());
        altKey(&scene.view, Qt::Key_Q, 16);
        QTRY_COMPARE(a.state(), QProcess::NotRunning);
        QTRY_COMPARE(manager.rowCount(), 0);
    }
    void desktopPictureSelectionAppliesAndClosingPreservesIt()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto *settings = qobject_cast<AppearanceSettings *>(scene.manager->appearance());
        QVERIFY(settings && settings->applyDesktopPicture("", "fill"));
        QImage image(80, 40, QImage::Format_RGB32);
        image.fill(QColor("#cf3148"));
        const auto path = scene.files.path() + "/Native picture.png";
        QVERIFY(image.save(path));
        const auto click = [&](const QString &name) {
            if (scene.view.grabWindow().isNull()) return false;
            auto *item = visualItem(scene.view.contentItem(), name);
            if (!item || !item->isVisible() || !item->isEnabled()) return false;
            item->parentItem()->ensurePolished();
            QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                             item->mapToScene(QPointF(item->width()/2, item->height()/2)).toPoint());
            return true;
        };
        // An application has the keyboard when the panel is opened over it.
        QProcess app;
        app.setProcessEnvironment(scene.childEnvironment());
        app.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Pictures"});
        const auto stop = qScopeGuard([&] {
            if (app.state() != QProcess::NotRunning) { app.kill(); app.waitForFinished(3000); }
        });
        QTRY_VERIFY(!first(*scene.manager, "Native Probe Pictures").isEmpty());
        const auto id = first(*scene.manager, "Native Probe Pictures").value("id").toULongLong();
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QDBusInterface probe("org.frankenstein.NativeProbePictures", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        QVERIFY(click("bar-entry-0"));
        QVERIFY(click("desktop-command-control-panels")); // Apple menu > Control Panels
        QVERIFY(click("desktop-command-desktop-picture"));
        auto *panel = scene.view.rootObject()->findChild<QObject *>("desktop-picture-dialog");
        QVERIFY(panel);
        QTRY_VERIFY(panel->property("opened").toBool());
        QVERIFY(!scene.manager->shellModal()); // The Control Panels window is modeless.
        auto *folder = visualItem(scene.view.contentItem(), "picture-folder");
        QVERIFY(folder);
        // Typing reaches the panel's field, and never the application behind it.
        QVERIFY(click("picture-folder"));
        QTRY_VERIFY(folder->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(folder, "selectAll"));
        QVERIFY(typeAscii(&scene.view, "typed here"));
        QTRY_COMPARE(folder->property("text").toString(), QString("typed here"));
        QCOMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString());
        folder->setProperty("text", scene.files.path());
        QVERIFY(click("picture-read-folder"));
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "picture-row-0"));
        QVERIFY(click("picture-row-0"));
        QCOMPARE(panel->property("draftPath").toString(), path);
        auto *preview = visualItem(scene.view.contentItem(), "picture-preview");
        QVERIFY(preview);
        QTRY_COMPARE(preview->property("status").toInt(), 1);
        QVERIFY(click("picture-layout-fit"));
        const auto previewPixel = [&] {
            const auto center = preview->mapToScene(QPointF(preview->width()/2, preview->height()/2));
            const auto dpr = scene.view.devicePixelRatio();
            return scene.view.grabWindow().pixelColor(qRound(center.x()*dpr), qRound(center.y()*dpr));
        };
        QTRY_COMPARE(previewPixel(), QColor("#cf3148"));
        QVERIFY(capture(scene.view, "native-desktop-picture-dialog.png"));
        QVERIFY(click("picture-set"));
        QTRY_COMPARE(settings->wallpaperPath(), path);
        QCOMPARE(settings->wallpaperLayout(), QString("fit"));
        // Closing the window gives the keyboard back to the application.
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTRY_VERIFY(!panel->property("opened").toBool());
        QTRY_VERIFY(client->hasActiveFocus());
        QTRY_VERIFY(probeAcceptsTextInput(probe));
        QVERIFY(typeAscii(&scene.view, "app"));
        QTRY_COMPARE(QDBusReply<QString>(probe.call("Text")).value(), QString("app"));
        probe.asyncCall("Finish");
        QTRY_COMPARE(app.state(), QProcess::NotRunning);
        auto *wallpaper = visualItem(scene.view.contentItem(), "desktop-wallpaper");
        QVERIFY(wallpaper);
        QTRY_COMPARE(wallpaper->property("status").toInt(), 1);
        const auto pixel = [&](int x, int y) {
            const auto capture = scene.view.grabWindow();
            const auto dpr = scene.view.devicePixelRatio();
            return capture.pixelColor(qRound(x*dpr), qRound(y*dpr));
        };
        QTRY_COMPARE(pixel(400, 60), QColor("#708b97"));
        QTRY_COMPARE(pixel(400, 180), QColor("#cf3148"));
        QVERIFY(capture(scene.view, "native-desktop-picture-applied.png"));
        QVERIFY(click("bar-entry-0"));
        QVERIFY(click("desktop-command-control-panels")); // Apple menu > Control Panels
        QVERIFY(click("desktop-command-desktop-picture"));
        QTRY_VERIFY(panel->property("opened").toBool());
        QVERIFY(click("picture-solid"));
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTRY_VERIFY(!panel->property("opened").toBool());
        QCOMPARE(settings->wallpaperPath(), path); // Not set: closing keeps the desktop as it is.
        AppearanceSettings restored(scene.files.path() + "/profile");
        QCOMPARE(restored.wallpaperPath(), path);
        QCOMPARE(restored.wallpaperLayout(), QString("fit"));
    }
    void firefoxUsesClassicFrameControls_data()
    {
        QTest::addColumn<bool>("normalSettings");
        QTest::newRow("owned profile") << false;
        // Lily Hewitt's own profile under normal application settings: no Platinum styling at all.
        QTest::newRow("normal profile") << true;
    }
    void firefoxUsesClassicFrameControls()
    {
        if (!QFileInfo::exists("/usr/lib/firefox/firefox"))
            QSKIP("Optional native Firefox frame qualification needs installed Firefox.");
        QFETCH(bool, normalSettings);
        NativeScene scene;
        auto &manager = *scene.manager;
        const auto fakeHome = scene.files.path() + "/home";
        QHash<QByteArray, QByteArray> saved;
        const auto restore = qScopeGuard([&] {
            for (auto it = saved.cbegin(); it != saved.cend(); ++it)
                it.value().isNull() ? qunsetenv(it.key().constData()) : qputenv(it.key().constData(), it.value());
        });
        if (normalSettings)
        {
            for (const auto *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"})
                saved.insert(name, qEnvironmentVariableIsSet(name) ? qgetenv(name) : QByteArray());
            QVERIFY(QDir().mkpath(fakeHome));
            qputenv("HOME", fakeHome.toUtf8());
            qunsetenv("XDG_CONFIG_HOME");
            qunsetenv("XDG_DATA_HOME");
            qunsetenv("XDG_CACHE_HOME");
            manager.setNormalApplicationSettings(true);
        }
        WireTrace focusWire(scene.compositor);
        struct PointerCounts {
            QMap<qint64, QSet<uint>> bindings;
            QMap<qint64, int> buttons;
            QMap<qint64, uint> lastEnter, lastCursor;
        } pointerCounts;
        auto *pointerLogger=wl_display_add_protocol_logger(scene.compositor.display(),
            [](void *data,wl_protocol_logger_type direction,const wl_protocol_logger_message *m) {
                auto &counts=*static_cast<PointerCounts *>(data);
                pid_t pid=0;wl_client_get_credentials(wl_resource_get_client(m->resource),&pid,nullptr,nullptr);
                if(direction==WL_PROTOCOL_LOGGER_REQUEST && QByteArrayView(wl_resource_get_class(m->resource))=="wl_seat" && QByteArrayView(m->message->name)=="get_pointer")
                    counts.bindings[pid].insert(m->arguments[0].n);
                if(direction==WL_PROTOCOL_LOGGER_EVENT && QByteArrayView(wl_resource_get_class(m->resource))=="wl_pointer" && QByteArrayView(m->message->name)=="button")
                    ++counts.buttons[pid];
                if(QByteArrayView(wl_resource_get_class(m->resource))=="wl_pointer") {
                    if(direction==WL_PROTOCOL_LOGGER_EVENT && QByteArrayView(m->message->name)=="enter")
                        counts.lastEnter[pid]=m->arguments[0].u;
                    if(direction==WL_PROTOCOL_LOGGER_REQUEST && QByteArrayView(m->message->name)=="set_cursor")
                        counts.lastCursor[pid]=m->arguments[0].u;
                }
            },&pointerCounts);
        const auto stopPointerLogger=qScopeGuard([&]{wl_protocol_logger_destroy(pointerLogger);});
        QPointer<QQuickItem> diagnosticClient;
        // The owned profile is the session's own; the normal one is an ordinary profile in a
        // disposable home, without the Platinum userChrome or title-bar preference.
        const auto profileDirectory = [&]
        {
            return normalSettings ? fakeHome + "/firefox-profile" : scene.files.path() + "/profile/browsers/firefox";
        };
        const auto failureCapture = qScopeGuard(
            [&]
            {
                if (QTest::currentTestFailed())
                {
                    surfaceGeometry(scene.view, diagnosticClient);
                    capture(scene.view, "native-firefox-frame-failure.png");
                    focusWire.print();
                    const auto addons=QJsonDocument::fromJson(bytes(profileDirectory()+"/extensions.json")).object().value("addons").toArray();
                    for (const auto &addon:addons) {
                        const auto entry=addon.toObject();
                        if (entry.value("active").toBool()) qInfo()<<"Fixture active add-on:"<<entry.value("id").toString();
                    }
                }
            });
        const auto profile = profileDirectory();
        QVERIFY(QDir().mkpath(profile));
        // Only the disposable test profile skips welcome/default-browser prompts.
        QFile preferences(profile + "/prefs.js");
        QVERIFY(preferences.open(QIODevice::WriteOnly));
        preferences.write("user_pref(\"browser.aboutwelcome.enabled\", false);\n"
                          "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n"
                          "user_pref(\"browser.startup.homepage_override.mstone\", \"ignore\");\n"
                          "user_pref(\"datareporting.policy.firstRunURL\", \"\");\n"
                          // System-wide add-ons otherwise open onboarding tabs and
                          // intercept fixture input. This is a disposable test profile.
                          "user_pref(\"extensions.enabledScopes\", 1);\n"
                          "user_pref(\"extensions.autoDisableScopes\", 15);\n");
        preferences.close();
        QVERIFY(QDir().mkpath(scene.files.path() + "/applications"));
        QFile entry(scene.files.path() + "/applications/org.frankenstein.FirefoxFrame.desktop");
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[Desktop Entry]\nType=Application\nName=Firefox frame qualification\n"
                    "Exec=/usr/lib/firefox/firefox ");
        if (normalSettings)
            entry.write("--profile \"" + profile.toUtf8() + "\" ");
        entry.write("--new-window \"");
        QFile page(scene.files.path() + "/keyboard.html");
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("<!doctype html><title>Keyboard Fixture</title>"
                   "<input style='position:fixed;left:20px;top:110px;width:540px;height:32px;box-sizing:border-box' "
                   "onfocus=\"document.title='Focused Fixture'\" "
                   "oninput=\"document.title='Typed '+this.value\" "
                   "onkeyup=\"if(event.key==='End')document.title='Caret Fixture '+this.value\">"
                   "<script>const input=document.querySelector('input');"
                   "let pointerInfo='';document.addEventListener('mousedown',event=>{"
                   "pointerInfo=[event.target.tagName,event.clientX,event.clientY,event.button,event.buttons,event.detail,event.altKey,event.ctrlKey,event.metaKey].join(',');"
                   "document.title='Pointer Fixture '+pointerInfo},true);"
                   "input.addEventListener('mouseup',()=>{document.title=document.activeElement===input?'Focused Fixture':"
                   "'Unfocused Fixture '+pointerInfo+' active='+document.activeElement.tagName+' window='+document.hasFocus()});"
                   "input.addEventListener('mousemove',event=>{if(document.hasFocus() && document.activeElement!==input)"
                   "document.title='Hover Fixture INPUT '+event.clientX+','+event.clientY});"
                   "function ready(){requestAnimationFrame(()=>{if(document.hasFocus() && "
                   "!input.value && document.activeElement!==input)document.title='Ready Fixture '+innerWidth+' height='+innerHeight})}"
                   "addEventListener('load',ready);addEventListener('resize',ready);addEventListener('focus',ready)</script>");
        page.close();
        entry.write(QUrl::fromLocalFile(page.fileName()).toEncoded().replace("%", "%%"));
        entry.write("\"\n");
        entry.close();
        auto *catalog = qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QVERIFY(scene.show());
        auto *appearance = qobject_cast<AppearanceSettings *>(manager.appearance());
        QVERIFY(appearance && appearance->apply(0, true));
        if (!appearance->wallpaper().isEmpty())
        {
            auto *wallpaper = visualItem(scene.view.contentItem(), "desktop-wallpaper");
            QVERIFY(wallpaper);
            QTRY_COMPARE(wallpaper->property("status").toInt(), 1); // Image.Ready.
        }
        QTRY_VERIFY(catalog->ready() && !catalog->busy());
        manager.launchApplication("org.frankenstein.FirefoxFrame.desktop");
        QTRY_VERIFY_WITH_TIMEOUT(manager.rowCount() > 0, 15000);
        const auto browserWindow = [&]() -> QVariantMap
        {
            for (const auto &value : manager.snapshot().value("windows").toList())
                if (value.toMap().value("classicBrowserFrame").toBool())
                    return value.toMap();
            return {};
        };
        QTRY_VERIFY_WITH_TIMEOUT(!browserWindow().isEmpty(), 5000);
        const auto id = browserWindow().value("id").toULongLong();
        auto *client = qobject_cast<QWaylandQuickShellSurfaceItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        diagnosticClient = client;
        KeyCounter keyCounter;
        client->installEventFilter(&keyCounter);
        KeyCounter rootInput;
        scene.view.installEventFilter(&rootInput);
        int wireKeys = 0;
        auto *keyLogger = wl_display_add_protocol_logger(scene.compositor.display(),
            [](void *data, wl_protocol_logger_type direction, const wl_protocol_logger_message *m)
            {
                if (direction == WL_PROTOCOL_LOGGER_EVENT &&
                    QByteArrayView(wl_resource_get_class(m->resource)) == "wl_keyboard" &&
                    QByteArrayView(m->message->name) == "key")
                    ++*static_cast<int *>(data);
            }, &wireKeys);
        const auto stopKeyLogger = qScopeGuard([&] { wl_protocol_logger_destroy(keyLogger); });
        const auto browserPid = liveSurfaceClientPid(client->surface());
        QVERIFY(browserPid > 0);
        QVERIFY(browserWindow().value("serverDecorated").toBool());
        QVERIFY(browserWindow().value("hasCloseBox").toBool());
        manager.moveWindow(id, 130, 80);
        manager.resizeWindow(id, 800, 500);
        QTRY_COMPARE(browserWindow().value("width").toInt(), 800);
        auto *frame = visualItem(scene.view.contentItem(), "frame-" + QString::number(id));
        QVERIFY(frame);
        auto *xdg = qobject_cast<QWaylandXdgSurface *>(client->shellSurface());
        QVERIFY(xdg);
        qInfo() << "Firefox initial window geometry:" << xdg->windowGeometry()
                << "surface size:" << client->surface()->destinationSize();
        const auto aligned = [&]
        {
            const auto expected =
                frame->mapRectToScene(QRectF(3, 23, browserWindow().value("width").toInt(),
                                             browserWindow().value("height").toInt()));
            const auto actual = client->mapRectToScene(client->boundingRect());
            if (xdg->windowGeometry().topLeft() != QPoint() ||
                qAbs(actual.left() - expected.left()) > 0.5 ||
                qAbs(actual.top() - expected.top()) > 0.5 ||
                qAbs(actual.right() - expected.right()) > 0.5 ||
                qAbs(actual.bottom() - expected.bottom()) > 0.5)
                return false;
            const auto within = [&](auto &&self, QQuickItem *parent) -> bool
            {
                for (auto *child : parent->childItems())
                {
                    if (auto *item = qobject_cast<QWaylandQuickItem *>(child);
                        item && item->isVisible() && item->surface() &&
                        item->surface()->hasContent() &&
                        item->surface()->destinationSize().width() > 0 &&
                        item->surface()->destinationSize().height() > 0 &&
                        !expected.adjusted(-0.5, -0.5, 0.5, 0.5)
                             .contains(item->mapRectToScene(item->boundingRect())))
                        return false;
                    if (!self(self, child))
                        return false;
                }
                return true;
            };
            return within(within, client);
        };
        QTRY_VERIFY(aligned());
        // The head title can arrive before the input exists. Wait for the
        // fixture's load/frame signal instead of clicking an unfinished page.
        manager.activate(id);
        QTRY_VERIFY(client->hasActiveFocus());
        // Seat focus and an acknowledged buffer size can precede DOM focus and
        // the content process's new layout. The fixture confirms both explicitly.
        QTRY_VERIFY(browserWindow().value("title").toString().startsWith("Ready Fixture 800"));
        QVERIFY(!scene.view.grabWindow().isNull());
        const auto readyTitle=browserWindow().value("title").toString();
        const auto contentHeight=readyTitle.section("height=",1).section(' ',0,0).toInt();
        QVERIFY(contentHeight>0 && contentHeight<=500);
        // A normal single-line form control, at its DOM center. Account for
        // the browser toolbar using the fixture's reported viewport height.
        const auto inputSurfacePoint=QPointF(290,126+500-contentHeight);
        const auto firstInputPoint=client->mapToScene(client->mapFromSurface(inputSurfacePoint)).toPoint();
        QTest::mouseMove(&scene.view,firstInputPoint-QPoint(0,5));
        // Enter and button in one synthetic burst can precede GTK's processing
        // of its crossing event. Its cursor request acknowledges that exact
        // enter serial; then move onto the control and issue one real click.
        QTRY_VERIFY(pointerCounts.lastEnter.value(browserPid)!=0 &&
                    pointerCounts.lastCursor.value(browserPid)==pointerCounts.lastEnter.value(browserPid));
        QTest::mouseMove(&scene.view,firstInputPoint);
        // GTK's cursor request only acknowledges its toplevel crossing event. The content
        // process can still be processing hover/layout; require the real target's DOM motion
        // acknowledgement before the unchanged single press/release and focus assertion.
        QTRY_VERIFY(browserWindow().value("title").toString().startsWith("Hover Fixture INPUT "));
        QTest::mousePress(&scene.view,Qt::LeftButton,{},firstInputPoint);
        QTest::qWait(20);
        QTest::mouseRelease(&scene.view,Qt::LeftButton,{},firstInputPoint);
        qInfo()<<"Browser pointer bindings"<<pointerCounts.bindings.value(browserPid).size()<<"wire buttons"<<pointerCounts.buttons.value(browserPid)<<"active"<<browserWindow().value("active")<<"input enabled"<<client->inputEventsEnabled()<<"client press/double"<<keyCounter.mousePresses<<keyCounter.doubleClicks<<"root press/double"<<rootInput.mousePresses<<rootInput.doubleClicks;
        const bool pointerFocused=QTest::qWaitFor([&]{return browserWindow().value("title").toString().startsWith("Focused Fixture");},5000);
        if (!pointerFocused) {
            qInfo()<<"Firefox DOM state after pointer:"<<browserWindow().value("title")
                   <<"activated:"<<xdg->toplevel()->activated()
                   <<"seat root:"<<(scene.compositor.defaultSeat()->keyboardFocus()==client->surface());
            nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_Tab,{},15);
            nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_Tab,{},15);
            const bool tabFocused=QTest::qWaitFor([&]{return browserWindow().value("title").toString().startsWith("Focused Fixture");},1000);
            qInfo()<<"Firefox DOM focus after diagnostic Tab:"<<tabFocused<<browserWindow().value("title");
        }
        QVERIFY2(pointerFocused,"The single pointer click did not focus the fixture input.");
        QTRY_COMPARE(scene.compositor.defaultSeat()->keyboardFocus(), client->surface());
        qInfo() << "Browser input target before typing: root-active-focus" << client->hasActiveFocus()
                << "active-class" << (scene.view.activeFocusItem()
                    ? scene.view.activeFocusItem()->metaObject()->className() : "none");
        QVERIFY(typeAscii(&scene.view, "platinum"));
        qInfo() << "Browser input target after typing: root-active-focus" << client->hasActiveFocus()
                << "keyboard-root" << (scene.compositor.defaultSeat()->keyboardFocus() == client->surface())
                << "active-class" << (scene.view.activeFocusItem()
                    ? scene.view.activeFocusItem()->metaObject()->className() : "none");
        qInfo() << "Browser key counts: item presses" << keyCounter.presses << "wire events" << wireKeys;
        QTRY_VERIFY(browserWindow().value("title").toString().startsWith("Typed platinum"));
        // Lily Hewitt (2026-10-20): clicking away and back moved their Firefox. Neither the frame nor
        // the page inside it may move when the window loses or regains focus.
        const auto framePosition = frame->position();
        const auto contentArea = client->mapRectToScene(client->boundingRect());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(30, 690));
        QVERIFY(manager.desktopActive());
        QVERIFY(!scene.compositor.defaultSeat()->keyboardFocus());
        QTest::qWait(500); // The browser redraws itself as inactive.
        QVERIFY2(aligned() && client->mapRectToScene(client->boundingRect()) == contentArea,
                 qPrintable(QString("inactive geometry %1,%2").arg(xdg->windowGeometry().x()).arg(xdg->windowGeometry().y())));
        const auto inputPoint = client->mapToScene(client->mapFromSurface(inputSurfacePoint)).toPoint();
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, inputPoint); // classic activation click
        QTRY_VERIFY(!manager.desktopActive());
        QTest::qWait(500);
        QVERIFY(aligned() && client->mapRectToScene(client->boundingRect()) == contentArea);
        QCOMPARE(frame->position(), framePosition);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, inputPoint);
        QTRY_VERIFY(browserWindow().value("title").toString().startsWith("Focused Fixture"));
        QTRY_COMPARE(scene.compositor.defaultSeat()->keyboardFocus(),client->surface());
        // Rapid activation/clicks may select the existing word. Confirm client
        // focus and place the caret explicitly before testing appended input.
        nativeKeyEvent(&scene.view,QEvent::KeyPress,Qt::Key_End,{},107);
        nativeKeyEvent(&scene.view,QEvent::KeyRelease,Qt::Key_End,{},107);
        QTRY_VERIFY(browserWindow().value("title").toString().startsWith("Caret Fixture platinum"));
        QVERIFY(typeAscii(&scene.view, " works"));
        QTRY_VERIFY(browserWindow().value("title").toString().startsWith("Typed platinum works"));
        const auto clickBox = [&](const QString &kind)
        {
            auto *item = visualItem(scene.view.contentItem(), kind + QString::number(id));
            if (!item || !item->isVisible())
                return false;
            QTest::mouseClick(
                &scene.view, Qt::LeftButton, {},
                item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
            return true;
        };
        QVERIFY(capture(scene.view, "native-firefox-classic-frame.png"));
        QVERIFY(clickBox("shade-box-"));
        QTRY_VERIFY(browserWindow().value("collapsed").toBool());
        QVERIFY(clickBox("shade-box-"));
        QTRY_VERIFY(!browserWindow().value("collapsed").toBool());
        const int originalWidth = browserWindow().value("width").toInt();
        QVERIFY(clickBox("zoom-box-"));
        QTRY_VERIFY(browserWindow().value("width").toInt() != originalWidth);
        QVERIFY(clickBox("zoom-box-"));
        QTRY_COMPARE(browserWindow().value("width").toInt(), originalWidth);
        QTRY_VERIFY(aligned());
        QVERIFY(clickBox("close-box-"));
        QTRY_COMPARE(manager.rowCount(), 0);
        QTRY_VERIFY(!QFileInfo::exists(QString("/proc/%1").arg(browserPid)));
    }
#ifdef FRANKENSTEIN_GTK_PROBES
    void launchedGtkApplicationsUsePlatinumControlsAndRetainInput_data()
    {
        QTest::addColumn<bool>("normalSettings");
        QTest::newRow("private") << false;
        QTest::newRow("normal") << true;
    }
    void launchedGtkApplicationsUsePlatinumControlsAndRetainInput()
    {
        // Private: the session profile's folders. Normal (the installed default): the user's own
        // folders, here a disposable fake home, with the Platinum look from a private GTK theme
        // and nothing written into the user's GTK configuration.
        QFETCH(bool, normalSettings);
        NativeScene scene;
        auto &manager = *scene.manager;
        const auto fakeHome = scene.files.path() + "/home";
        QHash<QByteArray, QByteArray> saved;
        const auto restore = qScopeGuard([&] {
            for (auto it = saved.cbegin(); it != saved.cend(); ++it)
                it.value().isNull() ? qunsetenv(it.key().constData()) : qputenv(it.key().constData(), it.value());
        });
        if (normalSettings)
        {
            for (const auto *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"})
                saved.insert(name, qEnvironmentVariableIsSet(name) ? qgetenv(name) : QByteArray());
            QVERIFY(QDir().mkpath(fakeHome + "/.config/gtk-3.0"));
            qputenv("HOME", fakeHome.toUtf8());
            qunsetenv("XDG_CONFIG_HOME");
            qunsetenv("XDG_DATA_HOME");
            qunsetenv("XDG_CACHE_HOME");
            manager.setNormalApplicationSettings(true);
        }
        const auto expectedConfig = normalSettings ? fakeHome + "/.config" : scene.files.path() + "/profile/config";
        QPointer<QQuickItem> diagnosticClient;
        const auto failureCapture = qScopeGuard(
            [&]
            {
                if (QTest::currentTestFailed())
                {
                    surfaceGeometry(scene.view, diagnosticClient);
                    capture(scene.view, "native-gtk-input-failure.png");
                }
            });
        QVERIFY(QDir().mkpath(scene.files.path() + "/applications"));
        for (const auto &version : {"3", "4"})
        {
            QFile file(scene.files.path() + "/applications/org.frankenstein.GtkProbe" + version +
                       ".desktop");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(
                (QString("[Desktop Entry]\nType=Application\nName=GTK %1 style probe\nExec=\"")
                     .arg(version) +
                 QCoreApplication::applicationDirPath() + "/gtk-appearance-probe" + version +
                 "\"\n")
                    .toUtf8());
        }
        auto *catalog = qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        catalog->refresh();
        QVERIFY(scene.show());
        QTRY_VERIFY(catalog->ready() && !catalog->busy());
        for (const auto &version : {"3", "4"})
        {
            const auto title = QString("GTK %1 Platinum Probe").arg(version);
            manager.launchApplication(QString("org.frankenstein.GtkProbe%1.desktop").arg(version));
            QTRY_VERIFY_WITH_TIMEOUT(!first(manager, title).isEmpty(), 10000);
            const auto id = first(manager, title).value("id").toULongLong();
            QDBusInterface probe(QString("org.frankenstein.GtkProbe%1").arg(version), "/Probe",
                                 "org.frankenstein.GtkProbe");
            QTRY_VERIFY(probe.isValid());
            const auto state = [&] { return QDBusReply<QVariantMap>(probe.call("State")).value(); };
            auto *client = qobject_cast<QWaylandQuickItem *>(
                visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
            QVERIFY(client);
            diagnosticClient = client;
            const auto point = [&](QPointF local)
            { return client->mapToScene(client->mapFromSurface(local)).toPoint(); };
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, point({80, 63}));
            QTRY_VERIFY(state().value("entryFocused").toBool());
            QVERIFY(typeAscii(&scene.view, "Classic controls and native input"));
            QTRY_COMPARE(state().value("text").toString(),
                         QString("Classic controls and native input"));
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, point({100, 111}));
            QTRY_COMPARE(state().value("clicks").toInt(), 1);
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, point({24, 158}));
            QTRY_VERIFY(state().value("checked").toBool());
            const auto font = state().value("font").toString();
            qInfo().noquote() << "GTK" << version << "computed application font:" << font;
            QVERIFY(font.contains("Charcoal") || font.contains("DejaVu Sans"));
            QCOMPARE(QFileInfo(state().value("configHome").toString()).absoluteFilePath(),
                     QFileInfo(expectedConfig).absoluteFilePath());
            if (normalSettings)
            {
                QVERIFY(QDir(fakeHome + "/.config/gtk-3.0").isEmpty());
                QVERIFY(!QFileInfo::exists(fakeHome + "/.config/gtk-4.0/gtk.css"));
                QVERIFY(QFileInfo::exists(scene.files.path() + "/profile/share/themes/PlatinumReality/gtk-" +
                                          QString(version) + ".0/gtk.css"));
            }
            QVERIFY(capture(scene.view, QString("native-gtk%1-appearance%2.png").arg(version, normalSettings ? "-normal" : "")));
            const QDBusMessage reply = probe.call("Finish");
            QVERIFY(reply.type() != QDBusMessage::ErrorMessage);
            QTRY_COMPARE(manager.rowCount(), 0);
        }
    }
#endif
    void finderFindOpensSherlock()
    {
        // The 9.2.2 Finder's File ▸ Find… (Command-F) opened Sherlock; ours asks the desktop to.
        NativeScene scene;
        auto &manager = *scene.manager;
        QVERIFY(scene.show());
        const auto folder = scene.files.path() + "/Documents";
        QVERIFY(QDir().mkpath(folder));
        manager.launchFinder(folder);
        QTRY_VERIFY_WITH_TIMEOUT(manager.rowCount() == 1, 10000);
        const auto id = manager.snapshot().value("windows").toList().first().toMap().value("id").toULongLong();
        manager.activate(id);
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(client);
        QTRY_VERIFY(client->hasActiveFocus());
        QTest::qWait(300);
        auto *sherlock = scene.view.rootObject()->findChild<QQuickItem *>("sherlock-window");
        QVERIFY(sherlock && !sherlock->isVisible());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Meta, Qt::MetaModifier, 125);
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_F, Qt::MetaModifier, 33);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_F, Qt::MetaModifier, 33);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Meta, Qt::NoModifier, 125);
        QTRY_VERIFY_WITH_TIMEOUT(sherlock->isVisible(), 5000);
        QTRY_VERIFY(manager.desktopActive());
        QTRY_VERIFY(sherlock->property("front").toBool());
        QVERIFY(capture(scene.view, "native-finder-find-sherlock.png"));
        // A click on Sherlock clear of its controls stays with Sherlock. Lily Hewitt, 2026-11-16: it
        // went on to the window behind, which came forward instead.
        const auto behind = client->mapRectToScene(QRectF(0, 0, client->width(), client->height()));
        sherlock->setPosition(sherlock->parentItem()->mapFromScene(behind.topLeft() + QPointF(20, 10)));
        const auto edge = sherlock->mapToScene(QPointF(1, 30)).toPoint();
        QVERIFY(behind.contains(edge));
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, edge);
        QTest::qWait(300);
        QVERIFY(sherlock->property("front").toBool());
        QVERIFY(manager.desktopActive());
        QVERIFY(!client->hasActiveFocus());
    }
    void finderPopUpWindowsOpenFromTabsAtTheScreenBottom()
    {
        // Lily Hewitt, 2026-11-09: pop-up folder windows, measured in the 9.2.2 reference VM.
        NativeScene scene;
        auto &manager = *scene.manager;
        QVERIFY(scene.show());
        const auto folder = scene.files.path() + "/Apple Extras";
        QVERIFY(QDir().mkpath(folder + "/Inside"));
        const auto service =
            "org.frankenstein.Finder.p" +
            QString::fromLatin1(QCryptographicHash::hash(
                                    (scene.files.path() + "\n" + scene.files.path() + "/profile").toUtf8(),
                                    QCryptographicHash::Sha256).toHex().left(24));
        manager.launchFinder(folder);
        QTRY_COMPARE(manager.rowCount(), 1);
        QDBusInterface finder(service, "/Finder", "org.frankenstein.Finder");
        QTRY_VERIFY(finder.isValid());
        qulonglong id = 0;
        QTRY_VERIFY((id = [&]() -> qulonglong {
            const auto wireId = QDBusReply<QVariantMap>(finder.call("DirectoryState", folder)).value().value("surfaceId").toUInt();
            for (const auto &value : manager.snapshot().value("windows").toList())
                if (wireId && value.toMap().value("surfaceId").toUInt() == wireId)
                    return value.toMap().value("id").toULongLong();
            return 0;
        }()));
        // Right of the Control Strip, which covers a closed tab beneath it (as in 9.2.2). Resized first,
        // which waits for the Finder: a new window's first placement (a zero-delay timer) fits it whole
        // on the screen, and a move before it ran became x 474 at the first size, 640 wide (4 in 11
        // runs on Potato, 2026-11-16).
        auto *window = manager.findChild<ManagedWindow *>(QString(), Qt::FindDirectChildrenOnly);
        for (auto *candidate : manager.findChildren<ManagedWindow *>())
            if (candidate->id() == id) window = candidate;
        QVERIFY(window && window->id() == id);
        manager.resizeWindow(id, 300, 260);
        QTRY_VERIFY(window->width() == 300 && window->height() == 260);
        manager.moveWindow(id, 560, 120);
        QTRY_VERIFY2(window->x() == 560 && window->y() == 120,
                     qPrintable(QString("at %1,%2").arg(window->x()).arg(window->y())));
        QVERIFY(window->canPopUp());
        const auto screen = manager.primaryDisplayRect();
        // Frame: tab and edge 23, grip strip 13, bottom edge 4.
        const auto standsOnBottom = [&] { return window->y() + window->height() + 40 == screen.bottom() + 1; };
        // View ▸ as Pop-up Window: open, active, on the bottom of the screen, a tab for a title bar.
        QVERIFY(manager.setPopUp(id, true));
        QTRY_VERIFY(window->isPopUpOpen() && window->active() && standsOnBottom());
        QCOMPARE(window->x(), 560);
        auto *tab = visualItem(scene.view.contentItem(), "pop-up-tab-" + QString::number(id));
        auto *client = visualItem(scene.view.contentItem(), "client-" + QString::number(id));
        QVERIFY(tab && client);
        QTRY_VERIFY(tab->isVisible() && client->isVisible());
        QCOMPARE(tab->mapToScene({0, 0}).toPoint(), QPoint(560, window->y()));
        QVERIFY(!visualItem(scene.view.contentItem(), "title-bar-" + QString::number(id))->isVisible());
        QVERIFY(capture(scene.view, "native-popup-open.png"));
        const auto tabCentre = [&] { return tab->mapToScene({30, 10}).toPoint(); };
        // A click on the tab closes it: only the tab, on the bottom edge, and the desktop is active.
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, tabCentre());
        QTRY_VERIFY(!window->isPopUpOpen() && manager.desktopActive());
        QTRY_VERIFY(!client->isVisible());
        QTRY_COMPARE(tab->mapToScene({0, 20}).toPoint(), QPoint(560, screen.bottom() + 1));
        QVERIFY(capture(scene.view, "native-popup-closed.png"));
        // Again: it opens. A click on the desktop elsewhere closes it.
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, tabCentre());
        QTRY_VERIFY(window->isPopUpOpen() && window->active() && client->isVisible());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(900, 200));
        QTRY_VERIFY(!window->isPopUpOpen());
        // Dragged along the bottom, the tab moves; it opens there.
        auto from = tabCentre();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, from);
        QTest::mouseMove(&scene.view, from + QPoint(60, 0), 20);
        QTest::mouseMove(&scene.view, from + QPoint(150, 0), 20);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, from + QPoint(150, 0));
        QTRY_COMPARE(window->popUpTabX(), 710);
        QVERIFY(!window->isPopUpOpen());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, tabCentre());
        QTRY_VERIFY(window->isPopUpOpen() && window->x() == 710 && standsOnBottom());
        // The right grip: dragged up and right, the window grows upward and wider, still standing
        // on the bottom of the screen.
        auto *grip = visualItem(scene.view.contentItem(), "pop-up-grip-right-" + QString::number(id));
        QVERIFY(grip && grip->isVisible());
        from = grip->mapToScene({6, 5}).toPoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, from);
        QTest::mouseMove(&scene.view, from + QPoint(20, -20), 20);
        QTest::mouseMove(&scene.view, from + QPoint(40, -50), 20);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, from + QPoint(40, -50));
        QTRY_VERIFY(window->width() == 340 && window->height() == 310 && standsOnBottom());
        QCOMPARE(window->x(), 710);
        // The tab dragged up and away: a regular window again, its frame where the tab went.
        from = tabCentre();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, from);
        QTest::mouseMove(&scene.view, from + QPoint(0, -30), 20);
        QTest::mouseMove(&scene.view, from + QPoint(-50, -200), 20);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, from + QPoint(-50, -200));
        QTRY_VERIFY(!window->isPopUp() && window->active() && client->isVisible());
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "title-bar-" + QString::number(id))->isVisible());
        QTRY_COMPARE(QPoint(window->x(), window->y()), QPoint(660, from.y() - 200 - 10));
        // A title bar dragged to the very bottom of the screen: a pop-up again.
        auto *title = visualItem(scene.view.contentItem(), "title-bar-" + QString::number(id));
        from = title->mapToScene({120, 9}).toPoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, from);
        QTest::mouseMove(&scene.view, QPoint(from.x(), screen.bottom() - 100), 20);
        QTest::mouseMove(&scene.view, QPoint(from.x(), screen.bottom()), 20);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, QPoint(from.x(), screen.bottom()));
        QTRY_VERIFY(window->isPopUp() && window->isPopUpOpen() && standsOnBottom());
        // Only the Finder's own windows, and only this Finder's.
        QVERIFY(!manager.popUpForSurface(1, 1, 1));
    }
    void desktopFilesDropIntoExactFinderWindowsAndChildFolders()
    {
        NativeScene scene;
        auto &manager = *scene.manager;
        auto *desktop = qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(desktop);
        const auto left = scene.files.path() + "/One/Folder";
        const auto right = scene.files.path() + "/Two/Folder";
        QVERIFY(QDir().mkpath(left));
        QVERIFY(QDir().mkpath(right + "/Inside"));
        const QStringList names{"Move inside.txt", "Copy inside.txt", "Collision.txt",
                                "Cancelled.txt", "Chrome.txt"};
        for (const auto &name : names)
        {
            QFile file(desktop->directory() + '/' + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(name.toUtf8());
        }
        {
            QFile file(right + "/Collision.txt");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("destination preserved");
        }
        desktop->refresh();
        QVERIFY(scene.show());
        // Place the fixtures with real pointer drags before opening windows.
        int column = 0;
        for (const auto &name : names)
        {
            QTRY_VERIFY(visualItem(scene.view.contentItem(), "desktop-entry-" + name));
            QPointer<QQuickItem> icon =
                visualItem(scene.view.contentItem(), "desktop-entry-" + name);
            const auto start = icon->mapToScene(QPointF(50, 20)).toPoint();
            const QPoint end(200 + 150 * column++, 620);
            QTest::mousePress(&scene.view, Qt::LeftButton, {}, start);
            QTest::mouseMove(&scene.view, end, 40);
            QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, end);
            QTRY_VERIFY(!desktop->dragging());
        }
        const auto service =
            "org.frankenstein.Finder.p" +
            QString::fromLatin1(
                QCryptographicHash::hash(
                    (scene.files.path() + "\n" + scene.files.path() + "/profile").toUtf8(),
                    QCryptographicHash::Sha256)
                    .toHex()
                    .left(24));
        manager.launchFinder(left);
        QTRY_COMPARE(manager.rowCount(), 1);
        QDBusInterface finder(service, "/Finder", "org.frankenstein.Finder");
        QTRY_VERIFY(finder.isValid());
        const auto state = [&](const QString &path)
        { return QDBusReply<QVariantMap>(finder.call("DirectoryState", path)).value(); };
        const auto windowId = [&](const QString &path) -> qulonglong
        {
            const auto wireId = state(path).value("surfaceId").toUInt();
            if (!wireId)
                return 0;
            for (const auto &value : manager.snapshot().value("windows").toList())
                if (value.toMap().value("surfaceId").toUInt() == wireId)
                    return value.toMap().value("id").toULongLong();
            return 0;
        };
        QTRY_VERIFY(state(left).value("loaded").toBool() && windowId(left));
        const auto leftId = windowId(left);
        manager.moveWindow(leftId, 45, 65);
        manager.resizeWindow(leftId, 370, 300);
        manager.launchFinder(right);
        QTRY_COMPARE(manager.rowCount(), 2);
        QTRY_VERIFY(state(right).value("loaded").toBool() && windowId(right));
        const auto rightId = windowId(right);
        QVERIFY(rightId != leftId);
        // Resized before the move, which waits for the Finder: a new window's first placement fits it
        // whole on the screen, and a move before it ran became x 474 (as in finderPopUpWindowsOpenFromTabsAtTheScreenBottom).
        manager.resizeWindow(rightId, 370, 300);
        const auto window = [&](qulonglong id)
        {
            for (const auto &value : manager.snapshot().value("windows").toList())
                if (value.toMap().value("id").toULongLong() == id)
                    return value.toMap();
            return QVariantMap();
        };
        for (auto id : {leftId, rightId})
            QTRY_VERIFY(window(id).value("width").toInt() == 370 && window(id).value("height").toInt() == 300);
        manager.moveWindow(rightId, 600, 65);
        QTRY_COMPARE(window(rightId).value("x").toInt(), 600);
        auto *rightClient = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(rightId)));
        QVERIFY(rightClient);
        const auto rootPoint =
            rightClient->mapToScene(rightClient->mapFromSurface({140, 200})).toPoint();
        QPoint childPoint;
        for (const auto &value : qdbus_cast<QVariantList>(state(right).value("entries")))
        {
            const auto entry = qdbus_cast<QVariantMap>(value);
            if (entry.value("name").toString() == "Inside")
                childPoint =
                    rightClient
                        ->mapToScene(rightClient->mapFromSurface(
                            {entry.value("x").toReal() + entry.value("width").toReal() / 2,
                             entry.value("y").toReal() + entry.value("height").toReal() / 2}))
                        .toPoint();
        }
        QVERIFY(!childPoint.isNull());
        // Same process, different bus connection: a claimed PID is insufficient.
        {
            auto untrusted =
                QDBusConnection::connectToBus(QDBusConnection::SessionBus, "untrusted-folder-drop");
            const auto disconnect =
                qScopeGuard([] { QDBusConnection::disconnectFromBus("untrusted-folder-drop"); });
            QVERIFY(untrusted.isConnected());
            QDBusInterface denied(service, "/Finder", "org.frankenstein.Finder", untrusted);
            const QDBusReply<QString> result =
                denied.call("DropDirectory", state(right).value("surfaceId").toUInt(), 140, 200);
            QVERIFY(result.isValid());
            QVERIFY(result.value().isEmpty());
        }
        for (const auto &name : names)
        {
            const bool copy = name == "Copy inside.txt";
            const bool cancel = name == "Cancelled.txt";
            const bool chrome = name == "Chrome.txt";
            const bool conflict = name == "Collision.txt";
            QPointer<QQuickItem> icon =
                visualItem(scene.view.contentItem(), "desktop-entry-" + name);
            QVERIFY(icon);
            const auto start = icon->mapToScene(QPointF(50, 20)).toPoint();
            const auto end = chrome ? QPoint(750, 76) : copy ? childPoint : rootPoint;
            if (copy)
                nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier, 56);
            QTest::mousePress(&scene.view, Qt::LeftButton, copy ? Qt::AltModifier : Qt::NoModifier,
                              start);
            QTest::mouseMove(&scene.view, end, 40);
            QTRY_VERIFY(desktop->dragging());
            QTRY_COMPARE(manager.desktopDropWindow(), chrome ? qulonglong(0) : rightId);
            if (cancel)
                QTest::keyClick(&scene.view, Qt::Key_Escape);
            QTest::mouseRelease(&scene.view, Qt::LeftButton,
                                copy ? Qt::AltModifier : Qt::NoModifier, end);
            if (copy)
                nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Alt, {}, 56);
            QTRY_VERIFY(!desktop->dragging() && !desktop->busy());
            if (conflict)
            {
                QTRY_VERIFY(manager.shellModal());
                QCOMPARE(bytes(right + '/' + name), QByteArray("destination preserved"));
                QTest::keyClick(&scene.view, Qt::Key_Escape);
                QTRY_VERIFY(!manager.shellModal());
            }
            else if (!cancel && !chrome)
                QCOMPARE(bytes(right + (copy ? "/Inside/" : "/") + name), name.toUtf8());
            QCOMPARE(QFileInfo::exists(desktop->directory() + '/' + name),
                     copy || cancel || chrome || conflict);
            if (cancel || chrome)
            {
                QVERIFY(!QFileInfo::exists(right + '/' + name));
                QTRY_VERIFY(
                    (icon = visualItem(scene.view.contentItem(), "desktop-entry-" + name)) &&
                    icon->mapToScene(QPointF(50, 20)).toPoint() == start);
            }
            QCOMPARE(state(left).value("items").toInt(), 0);
        }
        QTRY_COMPARE(state(right).value("items").toInt(), 3);
        QVERIFY(capture(scene.view, "native-desktop-to-folder.png"));
        // Add two well-separated fixtures below the windows. Selection and the
        // group transfer then use real shell pointer input, not model selection.
        int groupX = 200;
        for (const auto &name : {"Group one.txt", "Group two.txt"})
        {
            {
                QFile file(desktop->directory() + '/' + name);
                QVERIFY(file.open(QIODevice::WriteOnly));
                file.write(name);
            }
            desktop->refresh();
            bool placed = false;
            for (int row = 0; row < desktop->rowCount(); ++row)
            {
                const auto index = desktop->index(row);
                if (desktop->data(index, DesktopItems::NameRole) != name)
                    continue;
                desktop->clearSelection();
                desktop->select(desktop->data(index, DesktopItems::KeyRole).toString());
                desktop->moveSelected(groupX - desktop->data(index, DesktopItems::XRole).toInt(),
                                      450 - desktop->data(index, DesktopItems::YRole).toInt());
                placed = true;
                groupX += 180;
                break;
            }
            QVERIFY(placed);
        }
        desktop->clearSelection();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, {180, 430});
        QTest::mouseMove(&scene.view, {500, 550}, 40);
        QTRY_VERIFY(desktop->selecting());
        QTRY_COMPARE(desktop->selectionCount(), 2);
        QVERIFY(capture(scene.view, "native-desktop-marquee.png"));
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, {500, 550});
        QVERIFY(!desktop->selecting());
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, {140, 420});
        QTest::mouseMove(&scene.view, {160, 560}, 40);
        QCOMPARE(desktop->selectionCount(), 0);
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QCOMPARE(desktop->selectionCount(), 2);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, {160, 560});
        auto *groupSource = visualItem(scene.view.contentItem(), "desktop-entry-Group one.txt");
        QVERIFY(groupSource);
        const auto groupStart = groupSource->mapToScene(QPointF(50, 20)).toPoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, groupStart);
        QCOMPARE(desktop->selectionCount(), 2);
        QTest::mouseMove(&scene.view, rootPoint, 40);
        QTRY_COMPARE(manager.desktopDropWindow(), rightId);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, rootPoint);
        QTRY_VERIFY(!desktop->dragging() && !desktop->busy());
        for (const auto &name : {"Group one.txt", "Group two.txt"})
        {
            QCOMPARE(bytes(right + '/' + name), QByteArray(name));
            QVERIFY(!QFileInfo::exists(desktop->directory() + '/' + name));
        }
        QTRY_COMPARE(state(right).value("items").toInt(), 5);
        QCOMPARE(state(left).value("items").toInt(), 0);
        manager.closeWindow(leftId);
        manager.closeWindow(rightId);
        QTRY_COMPARE(manager.rowCount(), 0);
    }
    void finderCopiesPastesAndDragsBetweenIconWindowsWithHostInput()
    {
        // Lily Hewitt, 2026-10-29: "cant copy paste cant drag files from one to another". Everything
        // here uses the host's own pointer (wlr-virtual-pointer through the owned Sway) and the
        // Command key, as a person does, on two Finder windows in icon view.
        NativeScene scene;
        auto &manager = *scene.manager;
        const auto alpha = scene.files.path() + "/Alpha", beta = scene.files.path() + "/Beta";
        QVERIFY(QDir().mkpath(alpha + "/Inside"));
        QVERIFY(QDir().mkpath(beta));
        for (const auto &name : {"Report.txt", "Dragged.txt", "Into.txt"})
        {
            QFile file(alpha + '/' + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(name);
        }
        QVERIFY(scene.show());
        const auto service =
            "org.frankenstein.Finder.p" +
            QString::fromLatin1(QCryptographicHash::hash(
                                    (scene.files.path() + "\n" + scene.files.path() + "/profile").toUtf8(),
                                    QCryptographicHash::Sha256)
                                    .toHex()
                                    .left(24));
        manager.launchFinder(alpha);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Alpha").isEmpty(), 10000);
        const auto alphaId = first(manager, "Alpha").value("id").toULongLong();
        manager.moveWindow(alphaId, 45, 65);
        manager.resizeWindow(alphaId, 400, 320);
        QDBusInterface finder(service, "/Finder", "org.frankenstein.Finder");
        QTRY_VERIFY(finder.isValid());
        const auto state = [&](const QString &directory)
        { return QDBusReply<QVariantMap>(finder.call("DirectoryState", directory)).value(); };
        QTRY_VERIFY(state(alpha).value("loaded").toBool());
        manager.launchFinder(beta);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Beta").isEmpty(), 10000);
        const auto betaId = first(manager, "Beta").value("id").toULongLong();
        // Resized before the move, after the window's first placement (see the pop-up test).
        manager.resizeWindow(betaId, 400, 320);
        QTRY_VERIFY(state(beta).value("loaded").toBool());
        QTRY_COMPARE(first(manager, "Beta").value("width").toInt(), 400);
        manager.moveWindow(betaId, 600, 65);
        QTRY_COMPARE(first(manager, "Beta").value("x").toInt(), 600);
        const auto evidence = qScopeGuard([&] {
            if (QTest::currentTestFailed())
            {
                capture(scene.view, "native-finder-host-failure.png");
                qInfo().noquote() << "Finder host-input failure:" << QJsonDocument::fromVariant(state(alpha)).toJson(QJsonDocument::Compact)
                                  << QJsonDocument::fromVariant(state(beta)).toJson(QJsonDocument::Compact);
            }
        });
        const auto filePoint = [&](qulonglong id, const QString &directory, const QString &name)
        {
            auto *client = qobject_cast<QWaylandQuickItem *>(
                visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
            if (!client)
                return QPoint(-1, -1);
            for (const auto &value : qdbus_cast<QVariantList>(state(directory).value("entries")))
            {
                const auto item = qdbus_cast<QVariantMap>(value);
                if (item.value("name").toString() == name)
                    return client->mapToScene(client->mapFromSurface(
                        QPointF(item.value("x").toReal() + item.value("width").toReal() / 2,
                                item.value("y").toReal() + item.value("height").toReal() / 3))).toPoint();
            }
            return QPoint(-1, -1);
        };
        const auto emptyPoint = [&](qulonglong id)
        {
            auto *client = qobject_cast<QWaylandQuickItem *>(
                visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
            return client ? client->mapToScene(client->mapFromSurface(QPointF(330, 270))).toPoint() : QPoint(-1, -1);
        };
        LineProcess driver;
        driver.process.setProcessEnvironment(QProcessEnvironment::systemEnvironment());
        driver.process.start(QCoreApplication::applicationDirPath() + "/virtual-pointer-driver");
        QVERIFY(!driver.next("driver-ready").isEmpty());
        const auto moveTo = [&](QPoint point) {
            return driver.send(QString("abs %1 %2 %3 %4").arg(point.x()).arg(point.y())
                                   .arg(scene.view.width()).arg(scene.view.height()), "ok");
        };
        const auto hostClick = [&](QPoint point) {
            if (!moveTo(point))
                return false;
            QTest::qWait(60);
            const bool ok = driver.send("button 272 1", "ok") && driver.send("button 272 0", "ok");
            QTest::qWait(120);
            return ok;
        };
        const auto hostDrag = [&](QPoint from, QPoint to) {
            if (!moveTo(from))
                return false;
            QTest::qWait(80);
            if (!driver.send("button 272 1", "ok"))
                return false;
            for (int step = 1; step <= 24; ++step)
            {
                if (!moveTo(from + (to - from) * step / 24))
                    return false;
                QTest::qWait(25);
            }
            QTest::qWait(150);
            const bool ok = driver.send("button 272 0", "ok");
            QTest::qWait(150);
            return ok;
        };
        // 1. Command-C on a selected file in Alpha, Command-V in Beta.
        QTRY_VERIFY(filePoint(alphaId, alpha, "Report.txt").x() > 0);
        QVERIFY(hostClick(filePoint(alphaId, alpha, "Report.txt")));
        QVERIFY(hostClick(filePoint(alphaId, alpha, "Report.txt")) || true);
        QTRY_COMPARE(state(alpha).value("selectedItems").toInt(), 1);
        QTRY_VERIFY(state(alpha).value("windowActive").toBool());
        commandKey(&scene.view, Qt::Key_C, 46);
        QVERIFY(hostClick(emptyPoint(betaId)));
        QTRY_VERIFY(state(beta).value("windowActive").toBool());
        commandKey(&scene.view, Qt::Key_V, 47);
        QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo::exists(beta + "/Report.txt"), "Command-V did not paste into Beta", 8000);
        QVERIFY(QFileInfo::exists(alpha + "/Report.txt"));
        // 2. Drag a file from Alpha's icons into Beta's window.
        QVERIFY(hostClick(emptyPoint(alphaId)));
        QTRY_VERIFY(state(alpha).value("windowActive").toBool());
        QTRY_VERIFY(filePoint(alphaId, alpha, "Dragged.txt").x() > 0);
        QVERIFY(hostDrag(filePoint(alphaId, alpha, "Dragged.txt"), emptyPoint(betaId)));
        QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo::exists(beta + "/Dragged.txt"), "The drag did not reach Beta", 8000);
        QTRY_VERIFY(!QFileInfo::exists(alpha + "/Dragged.txt"));
        // 3. Drag a file onto a folder icon in the same window.
        QTRY_VERIFY(filePoint(alphaId, alpha, "Into.txt").x() > 0 && filePoint(alphaId, alpha, "Inside").x() > 0);
        QVERIFY(hostDrag(filePoint(alphaId, alpha, "Into.txt"), filePoint(alphaId, alpha, "Inside")));
        QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo::exists(alpha + "/Inside/Into.txt"), "The drop on a folder icon did nothing", 8000);
        QVERIFY(capture(scene.view, "native-finder-host-input.png"));
        // 4. By finger, on the handheld's touchscreen: a long press opens the file's menu, and a
        // press, a pause and a slide carry the file into the other window.
        {
            QFile file(alpha + "/Touched.txt");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("touched");
        }
        auto *finger = QTest::createTouchDevice();
        QTRY_VERIFY(filePoint(alphaId, alpha, "Touched.txt").x() > 0);
        const auto touched = filePoint(alphaId, alpha, "Touched.txt");
        QTest::touchEvent(&scene.view, finger).press(0, touched, &scene.view);
        QTest::qWait(900);
        QTest::touchEvent(&scene.view, finger).release(0, touched, &scene.view);
        QTRY_VERIFY2_WITH_TIMEOUT(state(alpha).value("contextMenuVisible").toBool(),
                                  "A long press did not open the file's menu", 3000);
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTRY_VERIFY(!state(alpha).value("contextMenuVisible").toBool());
        const auto into = emptyPoint(betaId);
        QTest::touchEvent(&scene.view, finger).press(0, touched, &scene.view);
        QTest::qWait(350);
        for (int step = 1; step <= 24; ++step)
        {
            QTest::touchEvent(&scene.view, finger).move(0, touched + (into - touched) * step / 24, &scene.view);
            QTest::qWait(25);
        }
        QTest::qWait(150);
        QTest::touchEvent(&scene.view, finger).release(0, into, &scene.view);
        QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo::exists(beta + "/Touched.txt"), "A finger drag did not move the file", 8000);
        QTRY_VERIFY(!manager.nativeDragging());
        // And onto the desktop, whose drop goes through the desktop's own receiver.
        auto *desktopItems = qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(desktopItems);
        {
            QFile file(alpha + "/Fingered.txt");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("fingered");
        }
        QTRY_VERIFY_WITH_TIMEOUT(manager.snapshot().value("dropReceiverReady").toBool(), 10000);
        QTRY_VERIFY(filePoint(alphaId, alpha, "Fingered.txt").x() > 0);
        const auto fingered = filePoint(alphaId, alpha, "Fingered.txt");
        const QPoint onDesktop(300, 620);
        QTest::touchEvent(&scene.view, finger).press(0, fingered, &scene.view);
        QTest::qWait(350);
        for (int step = 1; step <= 24; ++step)
        {
            QTest::touchEvent(&scene.view, finger).move(0, fingered + (onDesktop - fingered) * step / 24, &scene.view);
            QTest::qWait(25);
        }
        QTRY_VERIFY(manager.nativeDragOnDesktop());
        QTest::touchEvent(&scene.view, finger).release(0, onDesktop, &scene.view);
        QTRY_VERIFY2_WITH_TIMEOUT(QFileInfo::exists(desktopItems->directory() + "/Fingered.txt"),
                                  "A finger drag did not reach the desktop", 8000);
        QTRY_VERIFY(!manager.nativeDragging() && !desktopItems->busy());
    }
    // Lily Hewitt, 2026-11-12: a Firefox tab dragged to her other monitor wouldn't come away. The desktop
    // took the tab's link as a file drop (and said it had no files), so Firefox never heard its tab
    // was let go over nothing. A tab drag now has nothing under it on the desktop: the browser
    // detaches it, and its new window opens where it was let go. The probe drags Firefox's types.
    void aBrowserTabLetGoOverTheDesktopDetachesWhereItLands()
    {
        NativeScene scene;
        auto &manager = *scene.manager;
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(manager.snapshot().value("dropReceiverReady").toBool(), 10000);
        auto *browser = new QProcess(&scene.view);
        browser->setProcessEnvironment(scene.childEnvironment());
        browser->start(QCoreApplication::applicationDirPath() + "/native-probe", {"Browser", "--tab-drag"});
        const auto stop = qScopeGuard([&] {
            if (browser->state() != QProcess::NotRunning) { browser->kill(); browser->waitForFinished(3000); }
        });
        QTRY_VERIFY_WITH_TIMEOUT(first(manager, "Native Probe Browser").value("active").toBool(), 10000);
        const auto id = first(manager, "Native Probe Browser").value("id").toULongLong();
        manager.moveWindow(id, 60, 80);
        QTRY_COMPARE(first(manager, "Native Probe Browser").value("x").toInt(), 60);
        QDBusInterface probe("org.frankenstein.NativeProbeBrowser", "/Probe", "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        auto *client = qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(), "client-" + QString::number(id)));
        QVERIFY(client);
        const auto start = client->mapToScene(client->mapFromSurface({120, 120})).toPoint();
        const QPoint end(700, 520); // Empty desktop.
        QSignalSpy errors(&manager, &NativeManager::errorOccurred);
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, start);
        QTest::mouseMove(&scene.view, start + QPoint(30, 0), 40);
        QTRY_VERIFY(manager.nativeDragging());
        QTest::mouseMove(&scene.view, end, 40);
        QTest::qWait(300);
        QVERIFY2(!manager.nativeDragOnDesktop(), "the desktop must not take a browser tab");
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, end, 40);
        QTRY_COMPARE(QDBusReply<int>(probe.call("LastDragResult")).value(), int(Qt::IgnoreAction));
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Detached Tab").isEmpty(), 10000);
        const auto detached = first(manager, "Detached Tab");
        QCOMPARE(detached.value("x").toInt(), end.x() - 80);
        QCOMPARE(detached.value("y").toInt(), end.y() - 12);
        QTest::qWait(300);
        QVERIFY2(errors.isEmpty(), qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));
        QVERIFY(capture(scene.view, "native-tab-detached.png"));
        probe.call("Finish");
    }
    void aDragGoesOnWhenItsWindowHasNoMonitor()
    {
        // Qt's own drag update (QWaylandQuickItemPrivate::handleDragUpdate) reads the source view's output
        // unchecked, as its full-screen and maximize handlers did (2026-11-14). reconcileSurfaces empties it
        // while the client has bound no monitor; this scene has no layout, so the test empties it mid-drag.
        // Platinum's drag handling never reaches that read today; this keeps it that way.
        NativeScene scene;
        auto &manager = *scene.manager;
        const auto from = scene.files.path() + "/Drag Source";
        QVERIFY(QDir().mkpath(from));
        {
            QFile file(from + "/Note.txt");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("note");
        }
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(manager.snapshot().value("dropReceiverReady").toBool(), 10000);
        manager.launchFinder(from);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Drag Source").isEmpty(), 10000);
        const auto sourceId = first(manager, "Drag Source").value("id").toULongLong();
        manager.moveWindow(sourceId, 45, 65);
        manager.resizeWindow(sourceId, 370, 300);
        const auto service =
            "org.frankenstein.Finder.p" +
            QString::fromLatin1(QCryptographicHash::hash((scene.files.path() + "\n" + scene.files.path() + "/profile").toUtf8(),
                                                         QCryptographicHash::Sha256).toHex().left(24));
        QDBusInterface finder(service, "/Finder", "org.frankenstein.Finder");
        QTRY_VERIFY(finder.isValid());
        const auto state = [&] { return QDBusReply<QVariantMap>(finder.call("DirectoryState", from)).value(); };
        QTRY_VERIFY(state().value("loaded").toBool());
        QTRY_COMPARE(first(manager, "Drag Source").value("width").toInt(), 370);
        auto *client = qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(), "client-" + QString::number(sourceId)));
        QVERIFY(client);
        const auto filePoint = [&]
        {
            for (const auto &value : qdbus_cast<QVariantList>(state().value("entries")))
            {
                const auto item = qdbus_cast<QVariantMap>(value);
                if (item.value("name").toString() == "Note.txt")
                    return client->mapToScene(client->mapFromSurface(QPointF(item.value("x").toReal() + item.value("width").toReal() / 2,
                                                                             item.value("y").toReal() + item.value("height").toReal() / 2))).toPoint();
            }
            return QPoint(-1, -1);
        };
        manager.activate(sourceId);
        QTRY_VERIFY(first(manager, "Drag Source").value("active").toBool());
        QTRY_VERIFY(filePoint().x() > 0);
        const auto start = filePoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, start);
        QTest::mouseMove(&scene.view, start + QPoint(28, 0), 40);
        QTRY_VERIFY(manager.nativeDragging());
        for (auto *view : client->surface()->views())
            view->setOutput(nullptr);
        QVERIFY(!client->view()->output());
        QTest::mouseMove(&scene.view, start + QPoint(60, 12), 40);
        QTest::mouseMove(&scene.view, start + QPoint(90, 20), 40);
        QVERIFY(manager.nativeDragging());
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, start + QPoint(90, 20));
        QTRY_VERIFY(!manager.nativeDragging());
        QVERIFY(QFileInfo::exists(from + "/Note.txt"));
    }
    void finderDragsReachDesktopAndBackgroundFoldersAndRightClickMenus()
    {
        NativeScene scene;
        auto &manager = *scene.manager;
        auto *desktop = qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(desktop);
        const auto from = scene.files.path() + "/Source", to = scene.files.path() + "/Destination";
        QVERIFY(QDir().mkpath(from));
        QVERIFY(QDir().mkpath(to));
        for (const auto &name :
             {"Moved.txt", "Copied.txt", "Cancelled.txt", "Conflict.txt", "Between.txt"})
        {
            QFile file(from + '/' + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(name);
        }
        {
            QFile file(desktop->directory() + "/Conflict.txt");
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("destination preserved");
        }
        QVERIFY(scene.show());
        QTRY_VERIFY_WITH_TIMEOUT(manager.snapshot().value("dropReceiverReady").toBool(), 10000);
        manager.launchFinder(from);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Source").isEmpty(), 10000);
        const auto sourceId = first(manager, "Source").value("id").toULongLong();
        manager.moveWindow(sourceId, 45, 65);
        manager.resizeWindow(sourceId, 370, 300);
        const auto service =
            "org.frankenstein.Finder.p" +
            QString::fromLatin1(
                QCryptographicHash::hash(
                    (scene.files.path() + "\n" + scene.files.path() + "/profile").toUtf8(),
                    QCryptographicHash::Sha256)
                    .toHex()
                    .left(24));
        QDBusInterface finder(service, "/Finder", "org.frankenstein.Finder");
        const auto failureEvidence = qScopeGuard(
            [&]
            {
                if (QTest::currentTestFailed())
                {
                    capture(scene.view, "native-folder-drop-failure.png");
                    qInfo().noquote() << "Drop failure state:"
                                      << QJsonDocument::fromVariant(manager.snapshot())
                                             .toJson(QJsonDocument::Compact);
                }
            });
        QTRY_VERIFY(finder.isValid());
        const auto state = [&](const QString &directory)
        { return QDBusReply<QVariantMap>(finder.call("DirectoryState", directory)).value(); };
        QTRY_VERIFY(state(from).value("loaded").toBool());
        QTRY_COMPARE(first(manager, "Source").value("width").toInt(), 370);
        manager.launchFinder(to);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Destination").isEmpty(), 10000);
        const auto destinationId = first(manager, "Destination").value("id").toULongLong();
        // Resized before the move, after the window's first placement (see the pop-up test).
        manager.resizeWindow(destinationId, 370, 300);
        QTRY_VERIFY(state(to).value("loaded").toBool());
        QTRY_COMPARE(first(manager, "Destination").value("width").toInt(), 370);
        manager.moveWindow(destinationId, 600, 65);
        QTRY_COMPARE(first(manager, "Destination").value("x").toInt(), 600);
        const auto filePoint = [&](const QString &name)
        {
            auto *client = qobject_cast<QWaylandQuickItem *>(
                visualItem(scene.view.contentItem(), "client-" + QString::number(sourceId)));
            if (!client)
                return QPoint(-1, -1);
            const auto entries = qdbus_cast<QVariantList>(state(from).value("entries"));
            for (const auto &value : entries)
            {
                const auto item = qdbus_cast<QVariantMap>(value);
                if (item.value("name").toString() != name)
                    continue;
                const QPointF local(item.value("x").toReal() + item.value("width").toReal() / 2,
                                    item.value("y").toReal() + item.value("height").toReal() / 2);
                return client->mapToScene(client->mapFromSurface(local)).toPoint();
            }
            return QPoint(-1, -1);
        };
        // Native menu in an inactive folder is a deliberate modern adaptation.
        QTRY_VERIFY(filePoint("Copied.txt").x() > 0);
        const auto contextPoint = filePoint("Copied.txt");
        QTest::mouseClick(&scene.view, Qt::RightButton, {}, contextPoint);
        QTRY_VERIFY(state(from).value("contextMenuVisible").toBool());
        QVERIFY(capture(scene.view, "native-finder-context.png"));
        nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
        nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
        QTRY_VERIFY(!state(from).value("contextMenuVisible").toBool());
        auto denied = QDBusMessage::createMethodCall("org.frankenstein.Desktop", "/Desktop",
                                                     "org.frankenstein.Desktop", "DropFiles");
        denied << QStringList{from + "/Moved.txt"} << QString();
        QDBusPendingCallWatcher denial(QDBusConnection::sessionBus().asyncCall(denied));
        QTRY_VERIFY(denial.isFinished());
        const QDBusPendingReply<bool> deniedReply = denial;
        QVERIFY(!deniedReply.isError());
        QVERIFY(!deniedReply.value());
        int dropIndex = 0;
        for (const auto &name :
             {QString("Moved.txt"), QString("Copied.txt"), QString("Cancelled.txt"),
              QString("Conflict.txt"), QString("Between.txt")})
        {
            manager.activate(sourceId);
            if (name == "Between.txt")
            {
                auto *broker = qobject_cast<MenuBroker *>(manager.menuBroker());
                QVERIFY(broker);
                QTRY_VERIFY(!broker->busy() && command(broker->menus(), "as List") >= 0);
                const auto listCommand = command(broker->menus(), "as List");
                auto *bar = visualItem(scene.view.contentItem(), "bar-entry-3");
                QVERIFY(bar);
                bar->parentItem()->ensurePolished();
                QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                                  bar->mapToScene(QPointF(20, 13)).toPoint());
                // Opening an exported menu starts asynchronous AboutToShow and
                // GetLayout calls. Its initially visible rows are disabled and
                // may be replaced until that preparation completes.
                QTRY_VERIFY(!broker->busy());
                QPointer<QQuickItem> item;
                QTRY_VERIFY((item = visualItem(scene.view.contentItem(),
                                               "menu-command-" + QString::number(listCommand))) &&
                            item->isVisible() && item->isEnabled() && item->width() > 100);
                item->parentItem()->ensurePolished();
                QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                                  item->mapToScene(QPointF(60, 12)).toPoint());
                QTRY_VERIFY(!manager.menuOpen());
                QTRY_VERIFY(state(from).value("listView").toBool());
            }
            // Drag from the active Source window: a first click on an inactive window only activates
            // it. Finder's own activation requests can arrive late in a slow (sanitizer) run, the
            // test's blocking D-Bus calls holding them up: closing its context menu, Qt re-activates
            // the window it last saw active, which may be Destination. Source must stay active.
            manager.activate(sourceId);
            QTRY_VERIFY(first(manager, "Source").value("active").toBool());
            for (int stable = 0; stable < 10; ++stable)
            {
                QTest::qWait(50);
                if (!first(manager, "Source").value("active").toBool())
                {
                    manager.activate(sourceId);
                    QTRY_VERIFY(first(manager, "Source").value("active").toBool());
                    stable = -1;
                }
            }
            QTRY_VERIFY(filePoint(name).x() > 0);
            const auto start = filePoint(name);
            const bool copy = name == "Copied.txt", cancel = name == "Cancelled.txt",
                       conflict = name == "Conflict.txt", between = name == "Between.txt";
            const QPoint end = between ? QPoint(750, 225) : QPoint(240 + 130 * dropIndex++, 610);
            QSignalSpy errors(&manager, &NativeManager::errorOccurred);
            qInfo().noquote() << "Testing file drop:" << name;
            if (copy)
                nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Alt, Qt::AltModifier, 56);
            QTest::mousePress(&scene.view, Qt::LeftButton, copy ? Qt::AltModifier : Qt::NoModifier,
                              start);
            // Which item took the press, for a drag that never starts.
            QT_WARNING_PUSH
            QT_WARNING_DISABLE_DEPRECATED
            const auto *grabber = scene.view.mouseGrabberItem();
            QT_WARNING_POP
            const QString pressedOn = grabber ? QString::fromLatin1(grabber->metaObject()->className()) + " '" +
                                                    grabber->objectName() + "'" : QString("no item");
            QString sourceInput;
            if (auto *item = qobject_cast<QWaylandQuickItem *>(
                    visualItem(scene.view.contentItem(), "client-" + QString::number(sourceId))))
                sourceInput = QString(" (Source item: enabled %1, input %2, region contains %3; menu open %4, shell modal %5)")
                                  .arg(item->isEnabled()).arg(item->inputEventsEnabled())
                                  .arg(item->inputRegionContains(item->mapFromScene(QPointF(start))))
                                  .arg(manager.menuOpen()).arg(manager.shellModal());
            QTest::mouseMove(&scene.view, start + QPoint(28, 0), 40);
            QTRY_VERIFY2(manager.nativeDragging(), qPrintable("No drag started; the press went to " + pressedOn + sourceInput));
            if (name == "Moved.txt")
            {
                const QDBusReply<bool> stale = finder.call("FinishFileDrag", "wrong-token");
                QVERIFY(stale.isValid());
                QVERIFY(!stale.value());
                QVERIFY(manager.nativeDragging());
            }
            QTest::mouseMove(&scene.view, end, 40);
            if (!between)
                QTRY_VERIFY(manager.nativeDragOnDesktop());
            if (cancel)
            {
                nativeKeyEvent(&scene.view, QEvent::KeyPress, Qt::Key_Escape, {}, 1);
                nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Escape, {}, 1);
            }
            if (name == "Moved.txt")
                QVERIFY(capture(scene.view, "native-folder-drag.png"));
            QTest::mouseRelease(&scene.view, Qt::LeftButton,
                                copy ? Qt::AltModifier : Qt::NoModifier, end);
            if (copy)
                nativeKeyEvent(&scene.view, QEvent::KeyRelease, Qt::Key_Alt, {}, 56);
            QTRY_VERIFY(!manager.nativeDragging());
            QTRY_VERIFY(!scene.compositor.defaultSeat()->pointer()->isButtonPressed());
            if (cancel)
            {
                QVERIFY(QFileInfo::exists(from + '/' + name));
                QVERIFY(!QFileInfo::exists(desktop->directory() + '/' + name));
            }
            else if (conflict)
            {
                QTRY_VERIFY(manager.shellModal());
                QCOMPARE(bytes(from + '/' + name), name.toUtf8());
                QCOMPARE(bytes(desktop->directory() + '/' + name),
                         QByteArray("destination preserved"));
                QTest::keyClick(&scene.view, Qt::Key_Escape);
                QTRY_VERIFY(!manager.shellModal());
            }
            else
            {
                const auto destination = (between ? to : desktop->directory()) + '/' + name;
                QTRY_VERIFY(QFileInfo::exists(destination) || !errors.isEmpty());
                QVERIFY2(
                    errors.isEmpty(),
                    qPrintable(errors.isEmpty() ? QString() : errors.first().first().toString()));
                QVERIFY(QFileInfo::exists(destination));
                QTRY_VERIFY(!desktop->busy());
                QCOMPARE(bytes(destination), name.toUtf8());
                QCOMPARE(QFileInfo::exists(from + '/' + name), copy);
            }
        }
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "desktop-entry-Moved.txt"));
        auto *icon = visualItem(scene.view.contentItem(), "desktop-entry-Moved.txt");
        QTest::mouseClick(&scene.view, Qt::RightButton, {},
                          icon->mapToScene(QPointF(50, 20)).toPoint());
        QTRY_VERIFY(manager.menuOpen());
        auto *duplicate = visualItem(scene.view.contentItem(), "context-duplicate");
        QVERIFY(duplicate);
        duplicate->parentItem()->ensurePolished();
        QVERIFY(capture(scene.view, "native-desktop-context.png"));
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          duplicate->mapToScene(QPointF(60, 12)).toPoint());
        QTRY_VERIFY(QFileInfo::exists(desktop->directory() + "/Moved copy.txt"));
        qInfo("All file drag/menu assertions completed; closing both windows of the shared Finder "
              "client");
        manager.closeWindow(sourceId);
        manager.closeWindow(destinationId);
        QTRY_COMPARE(manager.rowCount(), 0);
    }
    void applicationsBrowserFinderDocumentsAndClientDecorations()
    {
        NativeScene scene;
        WireTrace wire(scene.compositor);
        QElapsedTimer workflowClock;
        workflowClock.start();
        QString phase="start";
        const auto mark=[&](const QString &value) {
            phase=value;
            wire.mark(value);
            qInfo()<<"Application workflow"<<workflowClock.elapsed()<<"ms:"<<value;
        };
        const auto diagnose=qScopeGuard([&]{if(QTest::currentTestFailed()) {
            qWarning()<<"Application workflow failed in"<<phase<<"after"<<workflowClock.elapsed()<<"ms"
                      <<QJsonDocument::fromVariant(scene.manager->snapshot()).toJson(QJsonDocument::Compact);
            wire.print();
            capture(scene.view,"application-workflow-failure.png");
        }});
        QVERIFY(QDir().mkpath(scene.files.path() + "/applications"));
        auto metadata = [&](const QString &label, const QString &name, const QString &extra)
        {
            QFile file(scene.files.path() + "/applications/org.frankenstein.NativeProbe" + label +
                       ".desktop");
            return file.open(QIODevice::WriteOnly) &&
                   file.write(("[Desktop Entry]\nType=Application\nName=" + name +
                               "\nComment=Disposable native qualification application\nExec=\"" +
                               QCoreApplication::applicationDirPath() + "/native-probe\" " + label +
                               extra + "\nMimeType=text/plain;\n")
                                  .toUtf8()) > 0;
        };
        QVERIFY(metadata("Browser", "Catalog Probe", " %f"));
        QVERIFY(metadata("CSD", "Client Decoration Probe", " --frameless"));
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *catalog = qobject_cast<ApplicationCatalog *>(manager.applicationCatalog());
        QVERIFY(catalog);
        auto *browser = scene.view.rootObject()->findChild<QObject *>("application-browser");
        QVERIFY(browser);
        auto *search = scene.view.rootObject()->findChild<QQuickItem *>("application-search");
        QVERIFY(search);
        auto openBrowser = [&]
        {
            // Wait for the Apple menu's command and for the browser, as a person
            // would; the second opening follows a client's teardown and was
            // checked instantly (a sanitizer-speed race, 20261019T092759).
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(25, 13));
            QQuickItem *command = nullptr;
            if (!QTest::qWaitFor([&] {
                    command = visualItem(scene.view.contentItem(), "desktop-command-applications");
                    return command && command->isVisible() && command->isEnabled();
                }, 3000))
                return false;
            command->parentItem()->ensurePolished();
            QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                              command->mapToScene(QPointF(60, 12)).toPoint());
            return QTest::qWaitFor([&] { return browser->property("visible").toBool(); }, 3000);
        };
        mark("open catalog application");
        QVERIFY(openBrowser());
        QTRY_VERIFY(browser->property("opened").toBool());
        QTRY_VERIFY(search->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view, "Catalog"));
        QTRY_VERIFY(catalog->ready());
        QTRY_COMPARE(catalog->count(), 1);
        QTRY_VERIFY(browser->property("acceptEnabled").toBool());
        QVERIFY(manager.shellModal());
        QVERIFY(!scene.compositor.defaultSeat()->keyboardFocus());
        QVERIFY(capture(scene.view, "native-applications.png"));
        QTest::keyClick(&scene.view, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native Probe Browser").isEmpty(), 10000);
        QVERIFY(!manager.shellModal());
        QCOMPARE(manager.activeApplication(), QString("Catalog Probe"));
        QVERIFY(first(manager, "Native Probe Browser").value("serverDecorated").toBool());
        QDBusInterface probe("org.frankenstein.NativeProbeBrowser", "/Probe",
                             "org.frankenstein.NativeProbe");
        QTRY_VERIFY(probe.isValid());
        QCOMPARE(QDBusReply<QString>(probe.call("StyleName")).value(), QString("frankenstein"));
        manager.closeWindow(first(manager, "Native Probe Browser").value("id").toULongLong());
        QTRY_COMPARE(manager.rowCount(), 0);
        // Unmapping the last window is earlier than the process disconnect.
        // Until then the windowless app legitimately still owns the menu bar;
        // its subsequent exit cancels that app's menu tracking. Wait for the
        // owned app to finish before opening the next Finder/Apple menu.
        QTRY_COMPARE(manager.activeApplication(), QString("Finder"));

        mark("open client-decorated application");
        QVERIFY(openBrowser());
        QTRY_VERIFY(browser->property("opened").toBool());
        QTRY_VERIFY(search->hasActiveFocus());
        QVERIFY(typeAscii(&scene.view, "Decoration"));
        QTRY_COMPARE(catalog->count(), 1);
        QTRY_VERIFY(browser->property("acceptEnabled").toBool());
        QTest::keyClick(&scene.view, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native Probe CSD").isEmpty(), 10000);
        const auto csd = first(manager, "Native Probe CSD");
        QVERIFY(!csd.value("serverDecorated").toBool());
        QVERIFY(!csd.value("hasCloseBox").toBool());
        const auto csdId = csd.value("id").toULongLong();
        QVERIFY(!manager.policyState().windows.at({csdId}).shade_eligible);
        auto *frame = visualItem(scene.view.contentItem(), "frame-" + QString::number(csdId));
        QVERIFY(frame);
        QCOMPARE(frame->width(), qreal(csd.value("width").toInt()));
        QCOMPARE(frame->height(), qreal(csd.value("height").toInt()));
        manager.closeWindow(csdId);
        QTRY_COMPARE(manager.rowCount(), 0);
        QTRY_COMPARE(manager.activeApplication(), QString("Finder"));

        const auto documents = scene.files.path() + "/Documents";
        QVERIFY(QDir().mkpath(documents));
        const auto document = documents + "/Finder document.txt";
        {
            QFile file(document);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("Opened through Finder and the desktop.");
        }
        // A different executable on the same private bus cannot impersonate Finder.
        auto request = QDBusMessage::createMethodCall("org.frankenstein.Desktop", "/Desktop",
                                                      "org.frankenstein.Desktop", "OpenDocument");
        request << document << false;
        QDBusPendingCallWatcher denied(QDBusConnection::sessionBus().asyncCall(request));
        QTRY_VERIFY(denied.isFinished());
        const QDBusPendingReply<bool> denial = denied;
        QVERIFY(!denial.isError());
        QVERIFY(!denial.value());
        mark("launch Finder document window");
        manager.launchFinder(documents);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Documents").isEmpty(), 10000);
        const auto finderId = first(manager, "Documents").value("id").toULongLong();
        const auto finderService =
            "org.frankenstein.Finder.p" +
            QString::fromLatin1(
                QCryptographicHash::hash(
                    (scene.files.path() + "\n" + scene.files.path() + "/profile").toUtf8(),
                    QCryptographicHash::Sha256)
                    .toHex()
                    .left(24));
        QDBusInterface finder(finderService, "/Finder", "org.frankenstein.Finder");
        QTRY_VERIFY(finder.isValid());
        QTRY_VERIFY(QDBusReply<QVariantMap>(finder.call("DirectoryState", documents))
                        .value()
                        .value("loaded")
                        .toBool());
        // Loading the directory does not mean Qt has processed window activation
        // yet. Shortcut dispatch depends on the client-side active window too.
        QTRY_VERIFY(QDBusReply<QVariantMap>(finder.call("DirectoryState", documents))
                        .value().value("windowActive").toBool());
        auto *finderClient=qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(),"client-"+QString::number(finderId)));
        QVERIFY(finderClient && finderClient->surface());
        QTRY_COMPARE(scene.compositor.defaultSeat()->keyboardFocus(),finderClient->surface());
        mark("Finder activated; select document");
        commandKey(&scene.view, Qt::Key_A, 30);
        QTRY_COMPARE(QDBusReply<QVariantMap>(finder.call("DirectoryState", documents))
                         .value().value("selectedItems").toInt(),1);
        mark("document selected; open through Finder keyboard command");
        commandKey(&scene.view, Qt::Key_O, 24);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Finder document.txt").isEmpty(), 10000);
        mark("document opened; close editor");
        const auto documentApplication = manager.activeApplication();
        manager.closeWindow(first(manager, "Finder document.txt").value("id").toULongLong());
        QTRY_VERIFY(first(manager, "Finder document.txt").isEmpty());
        // The editor stays active without windows until it quits. A menu opened before then is
        // tracked in its context, and correctly closes when that application exits; wait for it.
        const auto running = [&](const QString &name) {
            for (const auto &entry : manager.applications())
                if (entry.toMap().value("name").toString() == name)
                    return true;
            return false;
        };
        if (documentApplication != "Finder")
            QTRY_VERIFY_WITH_TIMEOUT(!running(documentApplication), 10000);
        // The Control Strip's Applications module lists Finder below its panel command.
        mark("return to Finder through Control Strip");
        auto *applicationsModule = visualItem(scene.view.contentItem(), "control-strip-applications");
        QVERIFY(applicationsModule);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          applicationsModule->mapToScene(QPointF(16, 14)).toPoint());
        QQuickItem *finderRow = nullptr;
        QTRY_VERIFY((finderRow = visualItem(scene.view.contentItem(), "desktop-command-finder")) &&
                    finderRow->isVisible());
        finderRow->parentItem()->ensurePolished();
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          finderRow->mapToScene(QPointF(40, finderRow->height() / 2)).toPoint());
        QTRY_COMPARE(manager.activeApplication(), QString("Finder"));
        QTRY_VERIFY(!manager.menuOpen());
        auto *broker = qobject_cast<MenuBroker *>(manager.menuBroker());
        QVERIFY(broker);
        QTRY_VERIFY(!broker->busy() && command(broker->menus(), "Open With…") >= 0);
        broker->invoke(command(broker->menus(), "Open With…"), broker->generation(),
                       broker->revision());
        QTRY_VERIFY(browser->property("opened").toBool());
        QCOMPARE(browser->property("documentPath").toString(), document);
        QTRY_VERIFY(search->hasActiveFocus());
        mark("open document with chosen application");
        QVERIFY(typeAscii(&scene.view, "Catalog"));
        QTRY_COMPARE(catalog->count(), 1);
        auto *remember = visualItem(scene.view.contentItem(), "application-remember");
        QVERIFY(remember);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          remember->mapToScene(QPointF(10, remember->height() / 2)).toPoint());
        QVERIFY(remember->property("checked").toBool());
        QVERIFY(capture(scene.view, "native-open-with.png"));
        auto *open = visualItem(scene.view.contentItem(), "application-browser-accept");
        QVERIFY(open);
        QTest::mouseClick(
            &scene.view, Qt::LeftButton, {},
            open->mapToScene(QPointF(open->width() / 2, open->height() / 2)).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native Probe Browser").isEmpty(), 10000);
        QDBusInterface reopened("org.frankenstein.NativeProbeBrowser", "/Probe",
                                "org.frankenstein.NativeProbe");
        QTRY_VERIFY(reopened.isValid());
        QVERIFY(QDBusReply<QStringList>(reopened.call("Arguments")).value().contains(document));
        QTRY_VERIFY(QFileInfo(scene.files.path() + "/profile/associations.json").isFile());
        QCOMPARE(catalog->preferredApplication(document),
                 QString("org.frankenstein.NativeProbeBrowser.desktop"));
        QCOMPARE(bytes(document), QByteArray("Opened through Finder and the desktop."));
        manager.closeWindow(first(manager, "Native Probe Browser").value("id").toULongLong());
        manager.closeWindow(finderId);
        QTRY_COMPARE(manager.rowCount(), 0);
    }
    void desktopFileOperationsAndShellDialogsProtectDocuments()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *items = qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(items);
        const auto guarded = scene.files.path() + "/Guarded.txt";
        const auto source = items->directory() + "/Copy source.txt";
        for (const auto &path : {guarded, source})
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("protected contents");
        }
        QTRY_COMPARE(items->rowCount(), 3);
        QProcess editor;
        editor.setProcessEnvironment(scene.childEnvironment());
        editor.start(QCoreApplication::applicationDirPath() + "/frankenstein-editor", {guarded});
        QVERIFY(editor.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Guarded.txt").isEmpty(), 10000);
        const auto editorId = first(manager, "Guarded.txt").value("id").toULongLong();
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(35, 690));
        QVERIFY(manager.desktopActive());
        QVERIFY(clickDesktopCommand(scene, "new-folder"));
        auto *dialog = scene.view.rootObject()->findChild<QObject *>("desktop-name-dialog");
        auto *message = scene.view.rootObject()->findChild<QObject *>("desktop-message-dialog");
        auto *field = scene.view.rootObject()->findChild<QQuickItem *>("desktop-name-field");
        QVERIFY(dialog && message && field);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(field->hasActiveFocus());
        QVERIFY(manager.shellModal());
        QVERIFY(!scene.compositor.defaultSeat()->keyboardFocus());
        commandKey(&scene.view, Qt::Key_A, 30);
        QVERIFY(typeAscii(&scene.view, "Cancelled folder"));
        QCOMPARE(field->property("text").toString(), QString("Cancelled folder"));
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_VERIFY(!manager.shellModal());
        QVERIFY(!QFileInfo(items->directory() + "/Cancelled folder").exists());
        QVERIFY(clickDesktopCommand(scene, "new-folder"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(field->hasActiveFocus());
        commandKey(&scene.view, Qt::Key_A, 30);
        QVERIFY(typeAscii(&scene.view, "Native folder"));
        QCOMPARE(field->property("text").toString(), QString("Native folder"));
        QVERIFY(capture(scene.view, "native-desktop-create.png"));
        QSignalSpy accepted(dialog, SIGNAL(accepted()));
        QTest::keyClick(&scene.view, Qt::Key_Return);
        QTRY_COMPARE(accepted.count(), 1);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QTRY_VERIFY(!items->busy() && QFileInfo(items->directory() + "/Native folder").isDir());
        QTRY_VERIFY(!manager.shellModal());
        QTest::keyClick(&scene.view, Qt::Key_F2);
        QTRY_VERIFY(dialog->property("opened").toBool());
        commandKey(&scene.view, Qt::Key_A, 30);
        QVERIFY(typeAscii(&scene.view, "Renamed folder"));
        QCOMPARE(field->property("text").toString(), QString("Renamed folder"));
        QVERIFY(capture(scene.view, "native-desktop-naming.png"));
        QTest::keyClick(&scene.view, Qt::Key_Return);
        const auto renamed = items->directory() + "/Renamed folder";
        QTRY_VERIFY(!items->busy() && QFileInfo(renamed).isDir());
        QTRY_VERIFY(!manager.shellModal());
        QVERIFY(!QFileInfo(items->directory() + "/Native folder").exists());
        auto *sourceIcon = visualItem(scene.view.contentItem(), "desktop-entry-Copy source.txt");
        auto *folderIcon = visualItem(scene.view.contentItem(), "desktop-entry-Renamed folder");
        QVERIFY(sourceIcon && folderIcon);
        const auto start = sourceIcon->mapToScene(QPointF(50, 20)).toPoint();
        const auto finish = folderIcon->mapToScene(QPointF(50, 20)).toPoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, start);
        QTest::mouseMove(&scene.view, finish, 40);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, finish);
        QTRY_COMPARE(bytes(renamed + "/Copy source.txt"), QByteArray("protected contents"));
        QTRY_VERIFY(!items->busy());
        QVERIFY(!QFileInfo(source).exists());
        folderIcon = visualItem(scene.view.contentItem(), "desktop-entry-Renamed folder");
        QVERIFY(folderIcon);
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          folderIcon->mapToScene(QPointF(50, 20)).toPoint());
        commandKey(&scene.view, Qt::Key_D, 32);
        const auto copy = items->directory() + "/Renamed folder copy";
        QTRY_COMPARE(bytes(copy + "/Copy source.txt"), QByteArray("protected contents"));
        QTRY_VERIFY(!items->busy());
        QSignalSpy completed(items, &DesktopItems::operationFinished);
        commandKey(&scene.view, Qt::Key_Backspace, 14);
        QTRY_VERIFY(!items->busy() && !QFileInfo(copy).exists());
        QVERIFY(!completed.isEmpty());
        const auto trashed = completed.last()[1].toStringList().first();
        QCOMPARE(bytes(trashed + "/Copy source.txt"), QByteArray("protected contents"));
        QVERIFY(QFileInfo(scene.files.path() + "/profile/data/Trash/info/" +
                          QFileInfo(trashed).fileName() + ".trashinfo")
                    .isFile());
        auto *trashIcon = visualItem(scene.view.contentItem(), "desktop-entry-Trash");
        QVERIFY(trashIcon);
        QTest::mouseDClick(&scene.view, Qt::LeftButton, {},
                           trashIcon->mapToScene(QPointF(50, 20)).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Trash").isEmpty(), 10000);
        const auto trashId = first(manager, "Trash").value("id").toULongLong();
        const auto profile = scene.files.path() + "/profile";
        const auto service = "org.frankenstein.Finder.p" +
                             QString::fromLatin1(QCryptographicHash::hash(
                                                     (scene.files.path() + "\n" + profile).toUtf8(),
                                                     QCryptographicHash::Sha256)
                                                     .toHex()
                                                     .left(24));
        QDBusInterface finder(service, "/Finder", "org.frankenstein.Finder");
        QVERIFY(finder.isValid());
        const auto trashDirectory = profile + "/data/Trash/files";
        auto folderState = [&]
        { return QDBusReply<QVariantMap>(finder.call("DirectoryState", trashDirectory)).value(); };
        QTRY_VERIFY(folderState().value("loaded").toBool());
        QCOMPARE(folderState().value("items").toInt(), 1);
        auto *trashClient = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(trashId)));
        QVERIFY(trashClient);
        QTRY_VERIFY(trashClient->hasActiveFocus());
        QTRY_VERIFY(folderState().value("windowActive").toBool());
        // Restore through the real Finder's Select All / Put Away shortcuts.
        commandKey(&scene.view, Qt::Key_A, 30);
        QTRY_COMPARE(folderState().value("selectedItems").toInt(), 1);
        commandKey(&scene.view, Qt::Key_Y, 21);
        QTRY_COMPARE(bytes(copy + "/Copy source.txt"), QByteArray("protected contents"));
        QTRY_VERIFY(!folderState().value("busy").toBool());
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "desktop-entry-Renamed folder copy"));
        auto *copyIcon = visualItem(scene.view.contentItem(), "desktop-entry-Renamed folder copy");
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          copyIcon->mapToScene(QPointF(50, 20)).toPoint());
        QVERIFY(manager.desktopActive());
        QTest::keyClick(&scene.view, Qt::Key_F2);
        QTRY_VERIFY(dialog->property("opened").toBool());
        commandKey(&scene.view, Qt::Key_A, 30);
        QVERIFY(typeAscii(&scene.view, "Renamed folder"));
        QCOMPARE(field->property("text").toString(), QString("Renamed folder"));
        QTest::keyClick(&scene.view, Qt::Key_Return);
        QTRY_VERIFY(message->property("opened").toBool());
        QVERIFY(manager.shellModal());
        QVERIFY(!scene.compositor.defaultSeat()->keyboardFocus());
        QVERIFY(capture(scene.view, "native-desktop-conflict.png"));
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_VERIFY(!manager.shellModal());
        QCOMPARE(bytes(copy + "/Copy source.txt"), QByteArray("protected contents"));
        QCOMPARE(bytes(renamed + "/Copy source.txt"), QByteArray("protected contents"));
        // Qt may replace a native toplevel while this long workflow is in the
        // Finder. Close the editor's current owned surface, as its frame does,
        // rather than an ID captured before the intervening dialog workflows.
        QVariantMap currentEditor;
        QTRY_VERIFY(!(currentEditor=first(manager,"Guarded.txt")).isEmpty());
        const auto currentEditorId=currentEditor.value("id").toULongLong();
        auto *currentClient=qobject_cast<QWaylandQuickItem *>(visualItem(scene.view.contentItem(),"client-"+QString::number(currentEditorId)));
        QVERIFY(currentClient);
        QCOMPARE(liveSurfaceClientPid(currentClient->surface()),editor.processId());
        if(currentEditorId!=editorId)
            qInfo()<<"Editor native surface replaced during Finder workflow:"<<editorId<<"to"<<currentEditorId;
        manager.closeWindow(currentEditorId);
        QTRY_COMPARE(editor.state(), QProcess::NotRunning);
        QVERIFY(first(manager, "Save Changes?").isEmpty());
        QCOMPARE(bytes(guarded), QByteArray("protected contents"));
        manager.closeWindow(trashId);
        QTRY_COMPARE(manager.rowCount(), 0);
        QVERIFY(manager.desktopActive());
    }
    void nativeApplicationPolicyAndMenuCommand()
    {
        QVERIFY2(QDBusConnection::sessionBus().isConnected(),
                 "Run scripts/qualify-native.sh: a private session bus is required.");
        QTemporaryDir fixture;
        QWaylandQuickCompositor compositor;
        QWaylandXdgShell shell(&compositor);
        QWaylandXdgDecorationManagerV1 decoration;
        std::unique_ptr<DesktopOutputGeometry> outputGeometry;
        std::unique_ptr<NativeMenuBridge> bridge;
        DesktopClientRetirement retireClients{&compositor};
        QQuickView view;
        view.resize(1120, 760);
        compositor.setSocketName("frankenstein-qualification");
        decoration.setExtensionContainer(&compositor);
        decoration.setPreferredMode(QWaylandXdgToplevel::ServerSideDecoration);
        compositor.create();
        shell.initialize();
        decoration.initialize();
        outputGeometry = std::make_unique<DesktopOutputGeometry>(&compositor, &view);
        bridge = std::make_unique<NativeMenuBridge>(&compositor);
        NativeManager manager(&compositor, &view, fixture.path(), fixture.path() + "/profile", {});
        manager.attachShell(&shell);
        const auto clearView = qScopeGuard([&] { releaseDesktopView(view); });
        const auto failureEvidence = qScopeGuard(
            [&]
            {
                if (QTest::currentTestFailed() && view.rootObject())
                {
                    capture(view, "native-policy-menu-failure.png");
                    qInfo().noquote() << "Policy failure state:"
                                      << QJsonDocument::fromVariant(manager.snapshot())
                                             .toJson(QJsonDocument::Compact)
                                      << "openMenu=" << view.rootObject()->property("openMenu");
                }
            });
        connect(bridge.get(), &NativeMenuBridge::endpointChanged, &manager,
                &NativeManager::setMenuEndpoint);
        view.rootContext()->setContextProperty("manager", &manager);
        view.setSource(QUrl("qrc:/desktop/src/desktop/Desktop.qml"));
        QVERIFY(view.status() != QQuickView::Error);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        qInfo("Nested display: %.2fx DPR; logical size %dx%d", view.devicePixelRatio(),
              view.width(), view.height());
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("WAYLAND_DISPLAY", QString::fromUtf8(compositor.socketName()));
        environment.insert("QT_QPA_PLATFORM", "wayland");
        environment.insert("QT_QPA_PLATFORMTHEME", "kde");
        environment.insert("QT_WAYLAND_DISABLE_WINDOWDECORATION", "1");
        environment.insert("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION", "shm");
        environment.insert("XDG_CONFIG_HOME", fixture.path() + "/config");
        environment.insert("XDG_DATA_HOME", fixture.path() + "/data");
        environment.insert("XDG_CACHE_HOME", fixture.path() + "/cache");
        environment.remove("DISPLAY");
        environment.remove("XAUTHORITY");
        environment.remove("WAYLAND_SOCKET");
        QProcess a, b;
        a.setProcessEnvironment(environment);
        b.setProcessEnvironment(environment);
        a.start(QCoreApplication::applicationDirPath() + "/native-probe", {"A"});
        QVERIFY(a.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native Probe A").isEmpty(), 10000);
        auto wa = first(manager, "Native Probe A");
        const auto aid = wa.value("id").toULongLong();
        auto *client = qobject_cast<QWaylandQuickItem *>(
            visualItem(view.contentItem(), "client-" + QString::number(aid)));
        auto *frame = visualItem(view.contentItem(), "frame-" + QString::number(aid));
        QVERIFY(client);
        QVERIFY(frame);
        QTRY_VERIFY(client->surface());
        const auto expected = QSizeF(client->surface()->destinationSize());
        QTRY_VERIFY(qAbs(client->mapRectToItem(frame, client->boundingRect()).width() -
                         expected.width()) < 0.01);
        QTRY_VERIFY(qAbs(client->mapRectToItem(frame, client->boundingRect()).height() -
                         expected.height()) < 0.01);
        QTRY_VERIFY(qAbs(client->mapRectToItem(frame, client->boundingRect()).width() -
                         (frame->width() - 6)) < 0.01);
        QTRY_VERIFY(qAbs(client->mapRectToItem(frame, client->boundingRect()).height() -
                         (frame->height() - 27)) < 0.01);
        QDBusInterface apiA("org.frankenstein.NativeProbeA", "/Probe",
                            "org.frankenstein.NativeProbe");
        QVERIFY(apiA.isValid());
        const QSize before(wa.value("width").toInt(), wa.value("height").toInt());
        auto *appearance = qobject_cast<AppearanceSettings *>(manager.appearance());
        QVERIFY(appearance && appearance->apply(600, true));
        manager.shade(aid);
        QVERIFY(first(manager, "Native Probe A").value("collapsed").toBool());
        QTRY_VERIFY(first(manager, "Native Probe A").value("shadeAnimating").toBool());
        QTRY_VERIFY(frame->height() > 23 && frame->height() < before.height() + 27);
        QVERIFY(frame->clip());
        QVERIFY(!compositor.defaultSeat()->keyboardFocus());
        QTest::keyClick(&view, Qt::Key_Z);
        QCOMPARE(QDBusReply<QString>(apiA.call("Text")).value(), QString());
        QCOMPARE(client->surface()->destinationSize(), before);
        QVERIFY(capture(view, "native-windowshade-midpoint.png"));
        manager.moveWindow(aid, 180, 100);
        QTRY_VERIFY(!first(manager, "Native Probe A").value("shadeAnimating").toBool());
        QCOMPARE(frame->height(), qreal(23));
        QVERIFY(!client->isVisible());
        manager.shade(aid);
        QTRY_VERIFY(first(manager, "Native Probe A").value("shadeAnimating").toBool());
        QVERIFY(!compositor.defaultSeat()->keyboardFocus());
        QTest::keyClick(&view, Qt::Key_Z);
        QTRY_VERIFY(!first(manager, "Native Probe A").value("shadeAnimating").toBool());
        QTRY_COMPARE(compositor.defaultSeat()->keyboardFocus(), client->surface());
        QCOMPARE(QDBusReply<QString>(apiA.call("Text")).value(), QString());
        QCOMPARE(client->surface()->destinationSize(), before);
        QCOMPARE(frame->height(), qreal(before.height() + 27));
        QVERIFY(!frame->clip());
        wa = first(manager, "Native Probe A");
        QCOMPARE(QSize(wa.value("width").toInt(), wa.value("height").toInt()), before);
        QCOMPARE(wa.value("x").toInt(), 180);
        manager.hideApplication();
        QVERIFY(!first(manager, "Native Probe A").value("visible").toBool());
        manager.activate(aid);
        QVERIFY(first(manager, "Native Probe A").value("visible").toBool());
        b.start(QCoreApplication::applicationDirPath() + "/native-probe", {"B"});
        QVERIFY(b.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native Probe B").isEmpty(), 10000);
        auto wb = first(manager, "Native Probe B");
        const auto bid = wb.value("id").toULongLong();
        manager.moveWindow(bid, 650, 300);
        QTest::qWait(100);
        // The first body click activates A and is consumed. Subsequent typing
        // must reach A's real Wayland client, not the shell or B.
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(220, 160));
        QTRY_VERIFY(first(manager, "Native Probe A").value("active").toBool());
        QTest::qWait(30);
        QCOMPARE(QDBusReply<int>(apiA.call("MousePresses")).value(), 0);
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(220, 160));
        QTRY_COMPARE(QDBusReply<int>(apiA.call("MousePresses")).value(), 1);
        // Reach the far edge of the content, which lay outside the shrunken
        // surface on the original 1.5x capture. Input and visual units must agree.
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(513, 343));
        QTRY_COMPARE(QDBusReply<int>(apiA.call("MousePresses")).value(), 2);
        QVERIFY(qAbs(QDBusReply<int>(apiA.call("LastX")).value() - 330) <= 3);
        QVERIFY(qAbs(QDBusReply<int>(apiA.call("LastY")).value() - 220) <= 3);
        for (char key : QByteArray("native input"))
            QTest::keyClick(&view, key);
        QTRY_COMPARE(QDBusReply<QString>(apiA.call("Text")).value(), QString("native input"));
        auto *broker = qobject_cast<MenuBroker *>(manager.menuBroker());
        QVERIFY(broker);
        QTRY_VERIFY_WITH_TIMEOUT(
            !broker->busy() && command(broker->menus(), "Increment Probe") >= 0, 5000);
        const int action = command(broker->menus(), "Increment Probe");
        // Exercise the actual exported menu UI, not just its broker method.
        auto *bar = visualItem(view.contentItem(), "bar-entry-1");
        QVERIFY(bar);
        // Exported roots can replace the shell's fallback menu row. Its Row
        // positions are deferred until polish, even when labels already exist.
        bar->parentItem()->ensurePolished();
        QTRY_VERIFY(bar->isVisible() && bar->isEnabled() && bar->width() > 0);
        QTest::mouseClick(&view, Qt::LeftButton, {},
                          bar->mapToScene(QPointF(bar->width() / 2, 13)).toPoint());
        QTRY_VERIFY(manager.menuOpen());
        const auto itemName = "menu-command-" + QString::number(action);
        QTRY_VERIFY(!broker->busy());
        QTRY_VERIFY(view.rootObject()->property("exportPopup").value<QObject *>() &&
                    view.rootObject()
                        ->property("exportPopup")
                        .value<QObject *>()
                        ->property("opened")
                        .toBool());
        QPointer<QQuickItem> item;
        QTRY_VERIFY((item = visualItem(view.contentItem(), itemName)) && item->isVisible() &&
                    item->isEnabled() && item->width() > 0 &&
                    item->mapToScene(QPointF(0, 0)).y() >= 20);
        item->parentItem()->ensurePolished();
        QTest::mouseClick(
            &view, Qt::LeftButton, {},
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        QTRY_COMPARE(QDBusReply<int>(apiA.call("Counter")).value(), 1);
        const auto oldGeneration = broker->generation();
        const auto oldRevision = broker->revision();
        manager.activate(bid);
        broker->invoke(action, oldGeneration, oldRevision);
        QTest::qWait(100);
        QCOMPARE(QDBusReply<int>(apiA.call("Counter")).value(), 1);
        const auto evidence = qEnvironmentVariable(
            "FRANKENSTEIN_EVIDENCE_DIR", QCoreApplication::applicationDirPath() + "/artifacts");
        QDir().mkpath(evidence);
        QVERIFY(view.grabWindow().save(evidence + "/native-observed.png"));
        apiA.call("VetoClose", true);
        manager.closeWindow(aid);
        QTest::qWait(100);
        QVERIFY(!first(manager, "Native Probe A").isEmpty());
        apiA.call("Finish");
        QTRY_VERIFY(first(manager, "Native Probe A").isEmpty());
        QTRY_COMPARE(a.state(), QProcess::NotRunning);
        QDBusInterface apiB("org.frankenstein.NativeProbeB", "/Probe",
                            "org.frankenstein.NativeProbe");
        apiB.call("Finish");
        QTRY_COMPARE(b.state(), QProcess::NotRunning);
        QTRY_COMPARE(manager.rowCount(), 0);
        QTRY_COMPARE(manager.applications().size(), 1);
        QCOMPARE(manager.applications().first().toMap().value("name").toString(),
                 QString("Finder"));
        QVERIFY(manager.desktopActive());
        view.setSource({});
    }
    void realFinderAndEditorWorkflow()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        const auto root = scene.files.path() + "/Macintosh HD",
                   profile = scene.files.path() + "/finder-profile";
        QVERIFY(QDir().mkpath(root + "/Documents"));
        QProcess finder;
        finder.setProcessEnvironment(scene.childEnvironment());
        const auto finderProgram = QCoreApplication::applicationDirPath() + "/frankenstein-finder";
        finder.start(finderProgram, {"--root", root, "--profile", profile});
        QVERIFY(finder.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Hard Disk").isEmpty(), 10000);
        const auto rootId = first(manager, "Hard Disk").value("id").toULongLong();
        // A second real Finder process forwards to the existing folder owner.
        QProcess request;
        request.setProcessEnvironment(scene.childEnvironment());
        const QStringList arguments{"--root", root,     "--profile",
                                    profile,  "--open", root + "/Documents"};
        request.start(finderProgram, arguments);
        QVERIFY(request.waitForStarted());
        QTRY_COMPARE(request.state(), QProcess::NotRunning);
        QCOMPARE(request.exitCode(), 0);
        QTRY_COMPARE(manager.rowCount(), 2);
        QVERIFY(!first(manager, "Documents").isEmpty());
        request.start(finderProgram, arguments);
        QVERIFY(request.waitForStarted());
        QTRY_COMPARE(request.state(), QProcess::NotRunning);
        QCOMPARE(request.exitCode(), 0);
        QCOMPARE(manager.rowCount(), 2);
        // Persist an actual compositor-configured content size through Finder exit.
        QElapsedTimer resizeTimer;
        resizeTimer.start();
        manager.resizeWindow(rootId, 700, 390);
        QTRY_COMPARE(first(manager, "Hard Disk").value("width").toInt(), 700);
        QTRY_COMPARE(first(manager, "Hard Disk").value("height").toInt(), 390);
        qInfo("Background configure reached 700x390 in %lld ms", resizeTimer.elapsed());
        manager.closeWindow(rootId);
        QTRY_VERIFY(first(manager, "Hard Disk").isEmpty());
        manager.closeWindow(first(manager, "Documents").value("id").toULongLong());
        QTRY_COMPARE(finder.state(), QProcess::NotRunning);
        QTRY_COMPARE(manager.rowCount(), 0);
        finder.start(finderProgram, {"--root", root, "--profile", profile});
        QVERIFY(finder.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Hard Disk").isEmpty(), 10000);
        QTRY_COMPARE(first(manager, "Hard Disk").value("width").toInt(), 700);
        QTRY_COMPARE(first(manager, "Hard Disk").value("height").toInt(), 390);
        const auto document = root + "/Native document.txt";
        {
            QFile file(document);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("before"), 6);
        }
        QProcess editor;
        editor.setProcessEnvironment(scene.childEnvironment());
        editor.start(QCoreApplication::applicationDirPath() + "/frankenstein-editor", {document});
        QVERIFY(editor.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Native document.txt").isEmpty(), 10000);
        const auto editorWindow = first(manager, "Native document.txt");
        const auto eid = editorWindow.value("id").toULongLong();
        QTest::mouseClick(
            &scene.view, Qt::LeftButton, {},
            QPoint(editorWindow.value("x").toInt() + 30, editorWindow.value("y").toInt() + 55));
        commandKey(&scene.view, Qt::Key_A, 30);
        for (char key : QByteArray("saved through the native desktop"))
            QTest::keyClick(&scene.view, key);
        commandKey(&scene.view, Qt::Key_S, 31);
        QTRY_COMPARE(bytes(document), QByteArray("saved through the native desktop"));
        for (char key : QByteArray(" unsaved change"))
            QTest::keyClick(&scene.view, key);
        auto *broker = qobject_cast<MenuBroker *>(manager.menuBroker());
        QVERIFY(broker);
        QTRY_VERIFY(command(broker->menus(), "Save") >= 0);
        const auto saveCommand = command(broker->menus(), "Save");
        const auto previousGeneration = broker->generation();
        const auto previousRevision = broker->revision();
        altKey(&scene.view, Qt::Key_Q, 16);
        QTRY_VERIFY(!first(manager, "Save Changes?").isEmpty());
        const auto dialog = first(manager, "Save Changes?").value("id").toULongLong();
        QVERIFY(manager.policyState().windows.at({dialog}).modal);
        QVERIFY(!manager.policyState().windows.at({dialog}).shade_eligible);
        const auto alert = first(manager, "Save Changes?");
        QVERIFY(!alert.value("canResize").toBool());
        QVERIFY(!alert.value("canZoom").toBool());
        QVERIFY(!alert.value("hasCloseBox").toBool());
        altKey(&scene.view, Qt::Key_Q, 16); // Leave the application's save decision open.
        QCOMPARE(first(manager, "Save Changes?").value("id").toULongLong(), dialog);
        for (const auto &kind : {"close-box-", "zoom-box-", "shade-box-", "resize-box-"})
        {
            auto *control = visualItem(scene.view.contentItem(), kind + QString::number(dialog));
            QVERIFY(control);
            QVERIFY(!control->isVisible());
        }
        manager.resizeWindow(dialog, 800, 600);
        manager.zoom(dialog);
        QCOMPARE(first(manager, "Save Changes?").value("width"), alert.value("width"));
        QCOMPARE(first(manager, "Save Changes?").value("height"), alert.value("height"));
        QTRY_VERIFY(broker->interactionBlocked());
        QCOMPARE(broker->generation(), previousGeneration);
        QCOMPARE(command(broker->menus(), "Save"), saveCommand);
        auto entryValue = scene.view.rootObject()->property("barEntries");
        if (entryValue.metaType() == QMetaType::fromType<QJSValue>())
            entryValue = entryValue.value<QJSValue>().toVariant();
        const auto entries = entryValue.toList();
        QVERIFY(entries.size() > 1);
        QCOMPARE(entries[1].toMap().value("label").toString(), QString("File"));
        QVERIFY(!entries[1].toMap().value("enabled").toBool());
        auto *disabledFile = visualItem(scene.view.contentItem(), "bar-entry-1");
        QVERIFY(disabledFile);
        disabledFile->parentItem()->ensurePolished();
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          disabledFile->mapToScene(QPointF(20, 13)).toPoint());
        QVERIFY(manager.policyState().active.window.has_value());
        QCOMPARE(manager.policyState().active.window->value, dialog);
        QVERIFY(!manager.menuOpen());
        // Both a current action and one captured before the alert must be refused.
        broker->invoke(saveCommand, broker->generation(), broker->revision());
        broker->invoke(saveCommand, previousGeneration, previousRevision);
        QTest::qWait(100);
        QCOMPARE(bytes(document), QByteArray("saved through the native desktop"));
        QVERIFY(!first(manager, "Save Changes?").isEmpty());
        QVERIFY(capture(scene.view, "native-save-dialog.png"));
        manager.activate(eid);
        QCOMPARE(manager.policyState().active.window->value, dialog);
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_VERIFY(first(manager, "Save Changes?").isEmpty());
        QVERIFY(manager.policyState().windows.contains({eid}));
        QTRY_VERIFY(!broker->interactionBlocked());
        broker->invoke(saveCommand, previousGeneration, previousRevision);
        QTest::qWait(100);
        QCOMPARE(bytes(document), QByteArray("saved through the native desktop"));
        auto *editorClient = qobject_cast<QWaylandQuickItem *>(
            visualItem(scene.view.contentItem(), "client-" + QString::number(eid)));
        QVERIFY(editorClient);
        QTRY_VERIFY(editorClient->hasActiveFocus());
        QCOMPARE(scene.compositor.defaultSeat()->keyboardFocus(), editorClient->surface());
        commandKey(&scene.view, Qt::Key_S, 31);
        QTRY_COMPARE(bytes(document),
                     QByteArray("saved through the native desktop unsaved change"));
        manager.closeWindow(eid);
        QTRY_COMPARE(editor.state(), QProcess::NotRunning);
        manager.closeWindow(first(manager, "Hard Disk").value("id").toULongLong());
        QTRY_COMPARE(finder.state(), QProcess::NotRunning);
        QTRY_COMPARE(manager.rowCount(), 0);
    }
    void rendererTeardownWithConnectedClientKeepsDisplayAlive()
    {
        QProcess probe;
        const auto cleanupProbe = qScopeGuard(
            [&]
            {
                if (probe.state() != QProcess::NotRunning)
                {
                    probe.kill(); // Only this disposable, test-owned probe.
                    probe.waitForFinished(5000);
                }
            });
        {
            NativeScene scene;
            QVERIFY(scene.show());
            probe.setProcessEnvironment(scene.childEnvironment());
            probe.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Teardown"});
            QVERIFY(probe.waitForStarted());
            QTRY_VERIFY_WITH_TIMEOUT(!first(*scene.manager, "Native Probe Teardown").isEmpty(),
                                     10000);
            // Finish a rendered frame while the client is still connected.
            QVERIFY(capture(scene.view, "native-before-teardown.png"));
        }
        // Closing this display intentionally disconnects its disposable client.
        // The compositor must survive buffer release during renderer shutdown.
        QTRY_COMPARE(probe.state(), QProcess::NotRunning);
        {
            NativeScene scene;
            QVERIFY(scene.show());
            probe.setProcessEnvironment(scene.childEnvironment());
            probe.start(QCoreApplication::applicationDirPath() + "/native-probe", {"Abrupt"});
            QVERIFY(probe.waitForStarted());
            QTRY_VERIFY_WITH_TIMEOUT(!first(*scene.manager, "Native Probe Abrupt").isEmpty(),
                                     10000);
            QVERIFY(!scene.view.grabWindow().isNull());
            probe.kill(); // Deliberate failure injection for this disposable probe only.
            QTRY_COMPARE(probe.state(), QProcess::NotRunning);
            QTRY_COMPARE(scene.manager->rowCount(), 0);
            QVERIFY(capture(scene.view, "native-after-client-exit.png"));
        }
    }
    void desktopFilesLaunchNativeApplicationsAndKeepKeyboardFocus()
    {
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *items = qobject_cast<DesktopItems *>(manager.desktopItems());
        QVERIFY(items);
        const auto note = items->directory() + "/Desktop note.txt";
        {
            QFile file(note);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("Opened from the native desktop."), 31);
        }
        QVERIFY(QDir(items->directory()).mkdir("Desktop folder"));
        QTRY_COMPARE(items->rowCount(), 4);
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "desktop-entry-Desktop folder"));
        auto *folder = visualItem(scene.view.contentItem(), "desktop-entry-Desktop folder");
        QTest::mouseDClick(&scene.view, Qt::LeftButton, {},
                           folder->mapToScene(QPointF(50, 20)).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Desktop folder").isEmpty(), 10000);
        const auto finderId = first(manager, "Desktop folder").value("id").toULongLong();
        QVERIFY(!manager.desktopActive());
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(35, 690));
        QVERIFY(manager.desktopActive());
        QVERIFY(!scene.compositor.defaultSeat()->keyboardFocus());
        QVERIFY(!first(manager, "Desktop folder").value("active").toBool());
        auto *entry = visualItem(scene.view.contentItem(), "desktop-entry-Desktop note.txt");
        QVERIFY(entry);
        const auto before = entry->position();
        const auto press = entry->mapToScene(QPointF(50, 20)).toPoint();
        QTest::mousePress(&scene.view, Qt::LeftButton, {}, press);
        QTest::mouseMove(&scene.view, press + QPoint(-250, 90), 40);
        QTest::mouseRelease(&scene.view, Qt::LeftButton, {}, press + QPoint(-250, 90));
        QTRY_COMPARE(entry->position(), before + QPointF(-250, 90));
        QVERIFY(QFileInfo(scene.files.path() + "/profile/desktop.json").isFile());
        commandKey(&scene.view, Qt::Key_O, 24);
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Desktop note.txt").isEmpty(), 10000);
        const auto editorId = first(manager, "Desktop note.txt").value("id").toULongLong();
        QVERIFY(capture(scene.view, "native-desktop-files.png"));
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, QPoint(35, 690));
        QVERIFY(manager.desktopActive());
        QVERIFY(!scene.compositor.defaultSeat()->keyboardFocus());
        commandKey(&scene.view, Qt::Key_A, 30);
        QCOMPARE(items->selectionCount(), 4);
        for (char key : QByteArray("keys belong to the desktop"))
            QTest::keyClick(&scene.view, key);
        // A clean close proves background keyboard input did not dirty the editor.
        manager.closeWindow(editorId);
        QTRY_VERIFY(first(manager, "Desktop note.txt").isEmpty());
        QVERIFY(first(manager, "Save Changes?").isEmpty());
        QCOMPARE(bytes(note), QByteArray("Opened from the native desktop."));
        manager.closeWindow(finderId);
        QTRY_COMPARE(manager.rowCount(), 0);
        QVERIFY(manager.desktopActive());
        QCOMPARE(manager.applications().size(), 1);
    }
    void showcase()
    {
        // Pictures for the README (Lily Hewitt, 2026-11-11): a fresh account with Mac OS 9.2.2's
        // icons, cursors and sounds imported, and nothing personal. Runs only when asked:
        //   PLATINUM_SHOWCASE_DIR=<folder> PLATINUM_SHOWCASE_ASSETS=<imported assets folder>
        const auto out = qEnvironmentVariable("PLATINUM_SHOWCASE_DIR");
        const auto assets = qEnvironmentVariable("PLATINUM_SHOWCASE_ASSETS");
        if (out.isEmpty() || !QFileInfo(assets).isDir())
            QSKIP("Set PLATINUM_SHOWCASE_DIR and PLATINUM_SHOWCASE_ASSETS to take the README pictures");
        QVERIFY(QDir().mkpath(out));
        // Without imported files (an empty folder), the same pictures show the original artwork.
        const auto collection = QString("platinum-reality/assets/desktop-pictures/Ensemble Pictures");
        const bool imported = QDir(assets).exists("desktop-pictures/Ensemble Pictures");
        // The desktop and its applications read the imported assets from <data>/platinum-reality/assets.
        // PLATINUM_SHOWCASE_DISK names a home folder for the paths the pictures show (an empty
        // /home/you in a private mount); the imported assets go in its ~/.local/share.
        QTemporaryDir temporary;
        const auto home = qEnvironmentVariable("PLATINUM_SHOWCASE_DISK");
        const QDir data(home.isEmpty() ? temporary.path() : home + "/.local/share");
        QDirIterator files(assets, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (files.hasNext())
        {
            const auto from = files.next();
            const auto to = data.filePath("platinum-reality/assets/" + QDir(assets).relativeFilePath(from));
            QVERIFY(QDir().mkpath(QFileInfo(to).path()) && QFile::copy(from, to));
        }
        const auto previousData = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", data.path().toUtf8());
        const auto restoreData = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previousData); });
        // Stand-ins, so no picture shows this computer's boot menu, and Speech lists voices without
        // speaking: a boot menu with Platinum Reality alone, and espeak-ng's named voices.
        const auto standIn = [&](const QString &name, const QByteArray &script) {
            QFile file(temporary.filePath(name));
            if (!file.open(QIODevice::WriteOnly)) return QString();
            file.write(script);
            file.close();
            file.setPermissions(file.permissions() | QFile::ExeOwner);
            return file.fileName();
        };
        const auto previousHelpers = std::pair{qgetenv("FRANKENSTEIN_STARTUP_DISK_HELPER"), qgetenv("FRANKENSTEIN_SPEECH_PROGRAM")};
        const auto restoreHelpers = qScopeGuard([&] {
            qputenv("FRANKENSTEIN_STARTUP_DISK_HELPER", previousHelpers.first);
            qputenv("FRANKENSTEIN_SPEECH_PROGRAM", previousHelpers.second);
        });
        qputenv("FRANKENSTEIN_STARTUP_DISK_HELPER", standIn("platinum-startup-disk",
            "import json\nprint(json.dumps({'entries': [{'id': 'platinum-reality.efi', 'title': 'Platinum Reality',\n"
            "    'version': '7.3.11-arch1-2', 'default': True, 'current': True}]}))\n").toUtf8());
        qputenv("FRANKENSTEIN_SPEECH_PROGRAM", standIn("espeak-ng",
            "#!/bin/sh\n[ \"$1\" = --voices=variant ] || exit 0\necho 'Pty Language Age/Gender VoiceName File'\n"
            "for v in Annie Benjamin Linda Mr_Serious Steph; do echo \" 5 variant --/F $v !v/$v\"; done\n").toUtf8());
        NativeScene scene;
        QVERIFY(scene.show());
        auto &manager = *scene.manager;
        auto *root = scene.view.rootObject();
        auto environment = scene.childEnvironment();
        environment.insert("XDG_DATA_HOME", data.path());
        environment.insert("PLATINUM_PERSONAL_ASSETS", data.filePath("platinum-reality/assets"));
        QList<QProcess *> processes;
        const auto stop = qScopeGuard([&] {
            for (auto *process : processes)
                if (process->state() != QProcess::NotRunning) { process->kill(); process->waitForFinished(3000); }
        });
        const auto start = [&](const QString &program, const QStringList &arguments)
        {
            auto *process = new QProcess(&scene.view);
            processes << process;
            process->setProcessEnvironment(environment);
            process->start(QCoreApplication::applicationDirPath() + "/" + program, arguments);
            return process;
        };
        const auto shot = [&](const QString &name)
        {
            QTest::qWait(700); // Animations, icons and client frames settle.
            // The rainbow Apple reloads when the menu bar is rebuilt (a new active application).
            QTRY_VERIFY(!imported || [&] {
                auto *emblem = visualItem(scene.view.contentItem(), "menu-emblem");
                return emblem && emblem->isVisible() && emblem->property("status").toInt() == 1;
            }());
            QVERIFY2(scene.view.grabWindow().save(out + "/" + name + ".png"), qPrintable(name));
        };
        const auto pointAt = [&](const QString &name)
        {
            auto *item = visualItem(scene.view.contentItem(), name);
            return item ? item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint() : QPoint();
        };
        // A plain disk: the folders a new account has, and a few documents.
        const auto disk = home.isEmpty() ? scene.files.path() + "/Macintosh HD" : home;
        for (const auto *folder : {"Applications", "Documents", "Music", "Pictures", "System Folder"})
            QVERIFY(QDir().mkpath(disk + "/" + folder));
        for (const auto *file : {"Documents/Read Me.txt", "Documents/Shopping List.txt", "Documents/Letter.txt"})
        {
            QFile document(disk + "/" + file);
            QVERIFY(document.open(QIODevice::WriteOnly));
            document.write("Platinum Dreams\n");
        }
        start("frankenstein-finder", {"--root", disk, "--profile", scene.files.path() + "/finder-profile"});
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Hard Disk").isEmpty(), 10000);
        shot("01-desktop");

        // The Apple menu with Control Panels open.
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, pointAt("bar-entry-0"));
        QTRY_COMPARE(root->property("openMenu").toInt(), 0);
        QTest::mouseMove(&scene.view, pointAt("desktop-command-control-panels"));
        QTRY_VERIFY(root->property("openSubmenu").toInt() >= 0);
        shot("02-apple-menu");
        QTest::keyClick(&scene.view, Qt::Key_Escape);
        QTRY_COMPARE(root->property("openMenu").toInt(), -1);

        const auto command = [&](const QString &action)
        {
            QVERIFY(QMetaObject::invokeMethod(root, "dispatchShellCommand", Q_ARG(QVariant, QVariant(action)),
                                              Q_ARG(QVariant, QVariant(0))));
        };
        const auto closeShellWindow = [&](const QString &name)
        {
            auto *window = visualItem(scene.view.contentItem(), name);
            QVERIFY2(window, qPrintable(name));
            QVERIFY(QMetaObject::invokeMethod(window, "close"));
            QTRY_VERIFY(!window->isVisible());
        };
        // A laptop's radios and screen, as stand-ins on the private session bus (this computer has none):
        // Wi-Fi networks, Bluetooth devices, brightness and volume.
        auto iwdBus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "showcase-iwd");
        auto bluezBus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "showcase-bluez");
        auto client = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "showcase-client");
        const auto disconnect = qScopeGuard([] {
            for (const auto *name : {"showcase-iwd", "showcase-bluez", "showcase-client"})
                QDBusConnection::disconnectFromBus(name);
        });
        FakeIwd iwd(iwdBus);
        iwd.addNetwork("Home", "psk", -4500, true, true);
        iwd.addNetwork("Platinum Café", "open", -6200);
        iwd.addNetwork("Library", "8021x", -7000);
        iwd.addNetwork("Upstairs", "psk", -7800);
        FakeBluez bluez(bluezBus);
        bluez.addDevice("AA:00:00:00:00:01", "Wireless Headphones", "audio-headset", true, true, true, 80);
        bluez.addDevice("AA:00:00:00:00:02", "Bluetooth Mouse", "input-mouse", true, true, true, 60);
        bluez.addDevice("AA:00:00:00:00:03", "Game Controller", "input-gaming", true, true, false);
        bluez.change(FakeBluez::adapter, "org.bluez.Adapter1", "Alias", "Platinum Dreams");
        QVERIFY(iwdBus.registerVirtualObject("/", &iwd, QDBusConnection::SubPath) && iwdBus.registerService("net.connman.iwd"));
        QVERIFY(bluezBus.registerVirtualObject("/", &bluez, QDBusConnection::SubPath) && bluezBus.registerService("org.bluez"));
        WifiService wifi(client);
        BluetoothService bluetooth(client);
        QFile controlsScript(scene.files.path() + "/showcase-controls.py");
        QVERIFY(controlsScript.open(QIODevice::WriteOnly));
        controlsScript.write("import json\nprint(json.dumps({'error':'','state':{'volume':{'available':True,'value':70,"
                             "'muted':False},'brightness':{'available':True,'value':80},"
                             "'wifi':{'available':True,'enabled':True,'backend':'iwd'},"
                             "'bluetooth':{'available':True,'enabled':True}}}))\n");
        controlsScript.close();
        SystemControls controls(controlsScript.fileName());
        const auto substitute = [&](const char *name, QObject *service)
        {
            auto *item = root->findChild<QObject *>(name);
            QVERIFY2(item && item->setProperty("service", QVariant::fromValue(service)), name);
        };
        substitute("wifi-alert", &wifi);
        substitute("bluetooth-panel", &bluetooth);
        substitute("quick-controls", &controls);
        // Back to the session's own before these stack-owned stand-ins go.
        const auto unbind = qScopeGuard([&] {
            root->findChild<QObject *>("wifi-alert")->setProperty("service", QVariant::fromValue(manager.wifi()));
            root->findChild<QObject *>("bluetooth-panel")->setProperty("service", QVariant::fromValue(manager.bluetooth()));
            root->findChild<QObject *>("quick-controls")->setProperty("service", QVariant::fromValue(manager.systemControls()));
        });

        // Control Panels: one window, each panel restyled after its 9.2.2 original.
        auto *panels = visualItem(scene.view.contentItem(), "control-panels-window");
        QVERIFY(panels);
        // Two saved locations for Location Manager, with stand-in networks' names.
        auto *locations = qobject_cast<Locations *>(manager.locations());
        QVERIFY(locations);
        for (const auto &[name, network, volume] : {std::tuple{"Home", "Home", 45}, std::tuple{"Living Room TV", "Home 5G", 70}})
        {
            QVERIFY(locations->create(name));
            QVERIFY(locations->setSetting(name, "network", QVariantMap{{"name", network}}));
            QVERIFY(locations->setSetting(name, "sound", QVariantMap{{"volume", volume}}));
            QVERIFY(locations->setSetting(name, "timezone", QVariantMap{{"zone", "America/Los_Angeles"}}));
        }
        QVERIFY(locations->setCurrent("Home"));
        // Not Network: it lists this computer's own addresses. Not File Exchange: its applications are
        // this computer's.
        for (const auto *panel : {"appearance", "apple-menu-options", "control-strip", "sound", "monitors", "general",
                                  "date-time", "energy", "desktop-picture", "extensions-manager", "fingerprints",
                                  "keyboard", "location-manager", "memory", "mouse", "numbers", "speech",
                                  "startup-disk", "text", "bluetooth"})
        {
            if (QString(panel) == "location-manager")
            {
                auto *location = root->findChild<QObject *>("location-manager-panel");
                location->setProperty("editing", true);
                location->setProperty("edited", "Home");
                location->setProperty("selectedKey", "network");
            }
            QVERIFY(QMetaObject::invokeMethod(panels, "show", Q_ARG(QVariant, QVariant(panel))));
            QTRY_VERIFY(panels->isVisible() && panels->property("current").toString() == panel);
            if (QString(panel) == "sound") // The imported alert sounds, not this computer's devices.
                QTest::mouseClick(&scene.view, Qt::LeftButton, {}, pointAt("sound-tab-alerts"));
            if (QString(panel) == "desktop-picture" && imported)
            {
                // The imported 9.2.2 collection, with one of its pictures previewed (not set).
                auto *pictures = visualItem(scene.view.contentItem(), "desktop-picture-dialog");
                QVERIFY(pictures);
                QVERIFY(QMetaObject::invokeMethod(pictures, "showFolder",
                                                  Q_ARG(QVariant, QVariant(data.filePath(collection)))));
                QTRY_VERIFY(pictures->property("pictureRows").toList().size() > 6);
                QVERIFY(QMetaObject::invokeMethod(pictures, "selectPicture", Q_ARG(QVariant, QVariant(6))));
                QTest::qWait(1500);
            }
            shot(QString("03-control-panels-") + panel);
        }
        closeShellWindow("control-panels-window");

        // Control Strip modules open as menus, as in 9.2.2.
        for (const auto *module : {"appearance", "energy", "monitors", "wifi", "applications", "bluetooth"})
        {
            const auto at = pointAt(QString("control-strip-") + module);
            if (at.isNull())
                continue;
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, at);
            QTRY_VERIFY(!root->property("stripModule").toString().isEmpty());
            shot(QString("04-control-strip-") + module);
            QTest::keyClick(&scene.view, Qt::Key_Escape);
            QTRY_VERIFY(root->property("stripModule").toString().isEmpty());
        }
        QTest::mouseMove(&scene.view, QPoint(900, 400)); // No module's name tag in the next pictures.

        command("about");
        QTRY_VERIFY(visualItem(scene.view.contentItem(), "about-computer-window")->isVisible());
        shot("05-about-this-computer");
        closeShellWindow("about-computer-window");

        // The desk accessories together, with a sticky note, laid out side by side.
        manager.closeWindow(first(manager, "Hard Disk").value("id").toULongLong());
        QTRY_VERIFY(first(manager, "Hard Disk").isEmpty());
        for (const auto &[accessory, window, x, y] :
             {std::tuple{"note-pad", "note-pad-window", 40, 420}, std::tuple{"scrapbook", "scrapbook-window", 330, 390},
              std::tuple{"key-caps", "key-caps-window", 300, 60}, std::tuple{"calculator", "calculator-window", 40, 60}})
        {
            command(accessory);
            auto *item = visualItem(scene.view.contentItem(), window);
            QVERIFY2(item, window);
            QTRY_VERIFY(item->isVisible());
            item->setPosition(QPointF(x, y));
        }
        // A picture from the imported collection in the Scrapbook.
        auto *scrapbook = manager.property("scrapbook").value<QObject *>();
        QVERIFY(scrapbook);
        if (imported)
        {
            bool kept = false;
            QVERIFY(QMetaObject::invokeMethod(scrapbook, "addPicture", Q_RETURN_ARG(bool, kept), Q_ARG(QUrl,
                QUrl::fromLocalFile(data.filePath(collection + "/Blueberry Oxygen.jpg"))), Q_ARG(int, 0)));
            QVERIFY(kept);
        }
        for (const auto *key : {"1", "9", "9", "9"})
            QTest::mouseClick(&scene.view, Qt::LeftButton, {}, pointAt(QString("calculator-key-") + key));
        auto *notePad = visualItem(scene.view.contentItem(), "note-pad-text");
        QVERIFY(notePad);
        notePad->setProperty("text", "Things to do\n\n- Pick a desktop picture\n- Try Key Caps with Option held\n"
                                     "- Roll up a window with a double-click\n- Find something in the App Store");
        auto *stickies = manager.property("stickies").value<QObject *>();
        QVERIFY(stickies);
        QList<int> notes;
        for (const auto &[x, y, color, text] :
             {std::tuple{790, 410, "yellow", "Welcome to Platinum Dreams!"},
              std::tuple{830, 495, "pink", "Stickies stay where you leave them."}})
        {
            int note = 0;
            QVERIFY(QMetaObject::invokeMethod(stickies, "create", Q_RETURN_ARG(int, note), Q_ARG(int, x), Q_ARG(int, y),
                                              Q_ARG(QString, color)));
            QVERIFY(note > 0);
            notes << note;
            // A note reads its text once, as it appears; then it is typed into, as here.
            QTRY_VERIFY(visualItem(scene.view.contentItem(), "sticky-text-" + QString::number(note)));
            visualItem(scene.view.contentItem(), "sticky-text-" + QString::number(note))->setProperty("text", text);
        }
        shot("06-desk-accessories");
        for (const auto *window : {"calculator-window", "key-caps-window", "note-pad-window", "scrapbook-window"})
            closeShellWindow(window);

        // The App Store, on this computer's own package catalog (PLATINUM_PACKAGES_HELPER: a helper
        // that is not installed yet).
        start("platinum-app-store", {});
        QVERIFY(QMetaObject::invokeMethod(stickies, "setHidden", Q_ARG(bool, true)));
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "App Store").isEmpty(), 15000);
        QTest::qWait(6000); // The catalog loads in the background.
        shot("07-app-store");
        // Find a program and show what it is: the Find field has the keyboard.
        for (const auto character : QString("firefox"))
            QTest::keyClick(&scene.view, character.toLatin1());
        QTest::qWait(1500);
        const auto store = first(manager, "App Store");
        QTest::mouseClick(&scene.view, Qt::LeftButton, {},
                          QPoint(store.value("x").toInt() + 120, store.value("y").toInt() + 118));
        shot("07-app-store-firefox");
        manager.closeWindow(first(manager, "App Store").value("id").toULongLong());
        QTRY_VERIFY(first(manager, "App Store").isEmpty());

        // The Installer, with the test engine's disks (PLATINUM_SHOWCASE_SOURCE: this source tree).
        const auto source = qEnvironmentVariable("PLATINUM_SHOWCASE_SOURCE");
        if (!source.isEmpty())
        {
            const auto share = scene.files.path() + "/installer-share";
            QVERIFY(QDir().mkpath(share));
            QVERIFY(QFile::copy(source + "/packaging/installer/ReadMe.txt", share + "/ReadMe.txt"));
            QVERIFY(QFile::copy(source + "/LICENSE", share + "/LICENSE"));
            start("platinum-reality-installer", {"--engine", source + "/tests/fake_install_engine.py", "--share", share});
            QTRY_VERIFY_WITH_TIMEOUT(manager.rowCount() >= 1 && manager.activeWindowId() != 0, 15000);
            shot("08-installer-1");
            for (int page = 2; page <= 4; ++page)
            {
                QTest::keyClick(&scene.view, Qt::Key_Return);
                QTest::qWait(1500);
                shot(QString("08-installer-%1").arg(page));
            }
            manager.closeWindow(manager.activeWindowId());
            QTest::qWait(500);
        }

        // Everything together: Finder windows, About This Computer, the notes and the Apple menu.
        QVERIFY(QMetaObject::invokeMethod(stickies, "setHidden", Q_ARG(bool, false)));
        // One note, clear of the windows.
        QVERIFY(QMetaObject::invokeMethod(stickies, "move", Q_ARG(int, notes[0]), Q_ARG(int, 790), Q_ARG(int, 60)));
        QVERIFY(QMetaObject::invokeMethod(stickies, "remove", Q_ARG(int, notes[1])));
        start("frankenstein-finder", {"--root", disk, "--profile", scene.files.path() + "/finder-profile"});
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Hard Disk").isEmpty(), 10000);
        start("frankenstein-finder", {"--root", disk, "--profile", scene.files.path() + "/finder-profile",
                                      "--open", disk + "/Documents"});
        QTRY_VERIFY_WITH_TIMEOUT(!first(manager, "Documents").isEmpty(), 10000);
        command("about");
        auto *about = visualItem(scene.view.contentItem(), "about-computer-window");
        QTRY_VERIFY(about->isVisible());
        about->setPosition(QPointF(470, 300));
        shot("09-hero");
        QTest::mouseClick(&scene.view, Qt::LeftButton, {}, pointAt("bar-entry-0"));
        QTRY_COMPARE(root->property("openMenu").toInt(), 0);
        QTest::mouseMove(&scene.view, pointAt("desktop-command-control-panels"));
        QTRY_VERIFY(root->property("openSubmenu").toInt() >= 0);
        shot("09-hero-apple-menu");
        QTest::keyClick(&scene.view, Qt::Key_Escape);
    }
};
int main(int argc, char **argv)
{
    if (qEnvironmentVariable("FRANKENSTEIN_NATIVE_TEST") != "1")
        return 2;
    QGuiApplication app(argc, argv);
    app.setFont(classicInterfaceFont());
    NativeTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "native_tests.moc"
