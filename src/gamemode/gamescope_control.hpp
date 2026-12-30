#pragma once
// Gamescope's own controls, as Steam uses them on SteamOS (docs/game-mode.md): X11 properties
// on its Xwayland. The launcher and the games all run inside one Gamescope started with
// --steam; Gamescope shows the window whose app ID comes first in GAMESCOPECTRL_BASELAYER_APPID
// that has a window, and lists the app IDs that have one in GAMESCOPE_FOCUSABLE_APPS.
#include <QList>
#include <QObject>
#include <QString>
#include <cstdint>

struct xcb_connection_t;
class QWindow;

class GamescopeControl : public QObject
{
    Q_OBJECT
public:
    // Gamescope's scaling filters (GamescopeUpscaleFilter in its main.hpp).
    enum Filter : uint32_t { Linear = 0, Nearest = 1, Fsr = 2, Nis = 3, Pixel = 4 };

    explicit GamescopeControl(QObject *parent = nullptr);
    // False outside Gamescope (an ordinary X server, or no X11 at all): every call is then a no-op.
    bool available() const { return m_connection != nullptr && m_gamescope; }

    // Gives a window an app ID (STEAM_GAME), so the focus list can name it.
    void setWindowAppId(QWindow *window, uint32_t appId);
    // An overlay drawn over whatever is in front; with input, it gets the keyboard and pointer.
    void setOverlay(QWindow *window, bool input);
    void setFocusOrder(const QList<uint32_t> &appIds);
    void setFrameLimit(uint32_t fps);  // 0 = none
    void setScaling(Filter filter);
    // The game's resolution on Xwayland server 0; 0x0 = the screen's.
    void setGameResolution(uint32_t width, uint32_t height);
    QList<uint32_t> focusableApps() const;
    uint32_t focusedApp() const;

private:
    uint32_t atom(const char *name) const;
    void setRootCardinals(const char *name, const QList<uint32_t> &values);
    QList<uint32_t> rootCardinals(const char *name) const;

    xcb_connection_t *m_connection = nullptr;
    uint32_t m_root = 0;
    bool m_gamescope = false;
};
