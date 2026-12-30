#pragma once
// Controllers for Game Mode's launcher (SDL3's gamepad mapping, so the A button is A on every
// pad). SDL reads the evdev devices directly, so this works whichever window Gamescope has in
// front; the launcher ignores everything but the Guide button while a game is playing.
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QTimer>

class ControllerInput : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)
    Q_PROPERTY(QString name READ name NOTIFY connectedChanged)
public:
    explicit ControllerInput(QObject *parent = nullptr);
    ~ControllerInput() override;
    bool connected() const { return !m_pads.isEmpty(); }
    QString name() const { return m_name; }

    // What a button does, named for the launcher rather than for the pad.
    enum Action { Up, Down, Left, Right, Accept, Back, Options, Menu, PreviousTab, NextTab };
    Q_ENUM(Action)

signals:
    void action(ControllerInput::Action action);
    void connectedChanged();

private:
    void poll();
    void press(Action action, bool repeatable);
    void release(Action action);

    bool m_ready = false;
    QTimer m_timer;
    QHash<quint32, void *> m_pads;  // SDL joystick ID -> SDL_Gamepad *
    QString m_name;
    // Held direction (from the D-pad or the left stick) repeats like a held key.
    int m_held = -1;
    QElapsedTimer m_heldFor;
    qint64 m_nextRepeat = 0;
    int m_stickX = 0, m_stickY = 0;
    bool m_backHeld = false, m_startHeld = false;
};
