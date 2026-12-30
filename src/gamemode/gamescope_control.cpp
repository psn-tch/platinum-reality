#include "gamescope_control.hpp"
#include <QGuiApplication>
#include <QWindow>
#include <cstdlib>
#include <cstring>
#include <xcb/xcb.h>

GamescopeControl::GamescopeControl(QObject *parent) : QObject(parent)
{
    auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
    if (!x11 || !x11->connection())
        return;
    m_connection = x11->connection();
    m_root = xcb_setup_roots_iterator(xcb_get_setup(m_connection)).data->root;
    // Gamescope sets GAMESCOPE_WAYLAND_DISPLAY for its clients; its root carries the focus lists.
    m_gamescope = qEnvironmentVariableIsSet("GAMESCOPE_WAYLAND_DISPLAY") ||
                  !rootCardinals("GAMESCOPE_FOCUSABLE_APPS").isEmpty();
}

uint32_t GamescopeControl::atom(const char *name) const
{
    auto cookie = xcb_intern_atom(m_connection, 0, uint16_t(strlen(name)), name);
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(m_connection, cookie, nullptr);
    const uint32_t result = reply ? reply->atom : uint32_t(XCB_ATOM_NONE);
    free(reply);
    return result;
}

void GamescopeControl::setRootCardinals(const char *name, const QList<uint32_t> &values)
{
    if (!available())
        return;
    if (values.isEmpty())
        xcb_delete_property(m_connection, m_root, atom(name));
    else
        xcb_change_property(m_connection, XCB_PROP_MODE_REPLACE, m_root, atom(name), XCB_ATOM_CARDINAL, 32,
                            uint32_t(values.size()), values.constData());
    xcb_flush(m_connection);
}

QList<uint32_t> GamescopeControl::rootCardinals(const char *name) const
{
    QList<uint32_t> result;
    if (!m_connection)
        return result;
    auto cookie = xcb_get_property(m_connection, 0, m_root, atom(name), XCB_ATOM_CARDINAL, 0, 1024);
    xcb_get_property_reply_t *reply = xcb_get_property_reply(m_connection, cookie, nullptr);
    if (reply && reply->format == 32)
    {
        const auto *values = static_cast<const uint32_t *>(xcb_get_property_value(reply));
        const int count = xcb_get_property_value_length(reply) / 4;
        for (int i = 0; i < count; ++i)
            result.append(values[i]);
    }
    free(reply);
    return result;
}

void GamescopeControl::setWindowAppId(QWindow *window, uint32_t appId)
{
    if (!available() || !window)
        return;
    const auto id = uint32_t(window->winId());
    xcb_change_property(m_connection, XCB_PROP_MODE_REPLACE, id, atom("STEAM_GAME"), XCB_ATOM_CARDINAL, 32, 1, &appId);
    xcb_flush(m_connection);
}

void GamescopeControl::setOverlay(QWindow *window, bool input)
{
    if (!available() || !window)
        return;
    const auto id = uint32_t(window->winId());
    const uint32_t overlay = 1, focus = input ? 1 : 0;
    xcb_change_property(m_connection, XCB_PROP_MODE_REPLACE, id, atom("STEAM_OVERLAY"), XCB_ATOM_CARDINAL, 32, 1, &overlay);
    xcb_change_property(m_connection, XCB_PROP_MODE_REPLACE, id, atom("STEAM_INPUT_FOCUS"), XCB_ATOM_CARDINAL, 32, 1,
                        &focus);
    xcb_flush(m_connection);
}

void GamescopeControl::setFocusOrder(const QList<uint32_t> &appIds)
{
    setRootCardinals("GAMESCOPECTRL_BASELAYER_APPID", appIds);
}

void GamescopeControl::setFrameLimit(uint32_t fps)
{
    setRootCardinals("GAMESCOPE_FPS_LIMIT", {fps});
}

void GamescopeControl::setScaling(Filter filter)
{
    setRootCardinals("GAMESCOPE_NEW_SCALING_FILTER", {uint32_t(filter)});
    setRootCardinals("GAMESCOPE_NEW_SCALING_SCALER", {2});  // fit: the whole picture, never cropped
}

void GamescopeControl::setGameResolution(uint32_t width, uint32_t height)
{
    if (!width || !height)
        setRootCardinals("GAMESCOPE_XWAYLAND_MODE_CONTROL", {});
    else
        setRootCardinals("GAMESCOPE_XWAYLAND_MODE_CONTROL", {0, width, height, 0});
}

QList<uint32_t> GamescopeControl::focusableApps() const
{
    return rootCardinals("GAMESCOPE_FOCUSABLE_APPS");
}

uint32_t GamescopeControl::focusedApp() const
{
    const QList<uint32_t> focused = rootCardinals("GAMESCOPE_FOCUSED_APP");
    return focused.isEmpty() ? 0 : focused.first();
}
